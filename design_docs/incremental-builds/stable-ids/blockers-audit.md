# What still blocks per-unit caching after stable ids and type descriptors

Status: read-only audit, 2026-12-21. Nothing was built or run, and nothing under `/work` was changed.

Paths:
- `compiler/src/Compiler/` is shortened to `C/`.
- `runtime/src/codegen/` is shortened to `R/`.
- `runtime/src/jit/` is shortened to `J/`.

Evidence tags:
- **[V]** means I checked it in the code or in the dumps.
- **[I]** means it is inferred.

Scratch work is in `/tmp/stable-ids/audit-scratch/`:
- `order-*.txt`: the top-level op order of each dump.
- `ordcmp.py`
- `fe.txt`: the `_fast_evaluator` fan-in.

## 1. Verdict

**Yes: two hard blockers of the type-table kind remain.** Both are in the backend, and both are names or groupings counted across the whole module.

| # | Blocker | Why it has the type-table shape |
|---|---|---|
| H1 | **String-literal globals `__eco_str_N`** (`R/Passes/EcoToLLVMTypes.cpp:240-253`; the counter is advanced only at :251) and **string-case pattern globals `__eco_str_case_<caseId>_<i>`** (`R/Passes/EcoToLLVMControlFlow.cpp:1345-1358`, module-wide `caseCounter`). [V] | N is the op's position in module-wide demand order. Function bodies refer to the global by that name (`llvm.mlir.addressof`). The literal cache slot `__eco_strlit$__eco_str_N` (`R/Passes/EcoToLLVMGlobals.cpp:1472, 1514`) and the hidden declaration in every code unit carry the same N. **One new literal renames every later literal**, so every later function that has one gets a new JIT unit digest and new relocations. |
| H2 | **JIT data slices are cut by position**: definitions `[part*2000, part*2000+2000)` in module order (`R/EcoUnitLowering.cpp:262-275`; `J/EcoJITLink.h:68`). Each slice is its own cache entry (`J/EcoLazyEngine.cpp:798-830`). [V] | One added or removed global, including any new string literal from H1, moves every later slice boundary, so every later data slice misses the cache. |

Fan-in of H1 on the self-compile (dump `loc-s3-before.txt`) [V]:
- 2,495 of 58,897 functions (4.2 %) hold 17,667 non-empty `eco.string_literal` ops.
- 70 functions hold 105 string `case`s.

So adding one literal early in module order changes the unit keys of up to roughly 2.5k functions: every unit holding a literal-bearing function after the edit point.

**Blockers specific to one output level** (not to the JIT object cache):
- **B1: front-end MLIR bytecode.** The string, attribute, type and op-name tables are append-only in first-use order, and ops refer to them by index. Source: the-sett/elm-mlir `Mlir/Bytecode/StreamEncode.elm:8-13` (package copy; no in-tree source), driven from `C/GenerateMlir/Backend.elm:385-505`. [V]
  - A function's bytecode bytes therefore depend on every function emitted before it.
  - This blocks caching front-end output **per function as bytecode**. Cache per-function text or `Operation`s instead, or give each unit its own module and tables.
- **B2: AOT partitions.** Functions are assigned by longest-processing-time (LPT) bin packing over the whole program (`R/EcoSplit.cpp:739-767`; the SOLO_BIG rule uses the average load `total/N`). The partition count is `min(4*hw_concurrency, nDefined/128)` (`R/EcoBackend.cpp:1094-1107`). Globals go to the partition of their first referrer in module order (`R/EcoSplit.cpp:772-784`). [V]
  - One edit reshuffles nearly every partition.
  - The AOT path has no object cache today, so this matters only if AOT reuse is wanted. Fix: reuse the JIT unit plan and its key for AOT.
- **B3: JVM classes.** `P<i>` classes are packed greedily in module order (`R/jvm/JvmSymbols.cpp:336-361`). [V] One insertion moves every later function to another class, and callers' constant pools name `P<k>.method`. Every class changes.

**Not blockers, front end** [V]: the text dumps support the s3 result.
- For e1 and e2, the only functions whose bodies changed are the two `Prune_rebuild` specs. The new specs are the edit's own: `stableIdsProbe` in e1; `Array_indexedMap` re-specialized at the new lambda set in e2.
- `eco.global` CAF slots are identical across the edits.
- `eco.type_table` is byte-identical: the edits added no type.
- There are **no other module-level ops**: only `func.func`, 1,463 `eco.global` and one `eco.type_table`.
- There are no locations (`loc(` count 0) and no joinpoints.
- **Order:** the relative order of the 60,360 shared top-level ops is preserved; their longest common subsequence covers all of them, and **0 moved**. The new ops are inserted mid-module, at index 30,759 to 48,250, so **29,601 ops (49 %) change absolute index**.
- **Caveat:** these `.txt` dumps are bytecode re-printed by `ecoc --emit=mlir` (`R/ecoc.cpp:613-615`). MLIR re-numbers SSA values when printing, so the front-end local names (class B, A2) cannot show up in them.

## 2. Ranked findings

Reach levels:
- **T**: front-end MLIR text.
- **BC**: bytecode.
- **LL**: LLVM-dialect unit module, which is what the JIT unit digest hashes (`J/EcoUnitDigest.cpp:113-115`: generic form, debug info on).
- **O**: object code or symbol table.
- **L**: link.

| # | What | Cls | Where | Reaches | Blast radius of a typical edit | Severity | Cheapest fix (size) |
|---|---|---|---|---|---|---|---|
| H1 | `__eco_str_N`, `__eco_str_case_<id>_<i>` counted over the module | B/D | `R/Passes/EcoToLLVMTypes.cpp:240-253`; `EcoToLLVMControlFlow.cpp:1345-1358`; `EcoToLLVMGlobals.cpp:1472,1514` [V] | LL, O (relocations, symtab), data unit | Add one literal: every later literal-bearing function, up to about 2.5k on the self-compile, gets a new unit key | **blocker** | Name by content: `__eco_str_<hash of UTF-16 bytes>` (also dedupes), or `<ownerSym>$str<k>` with a per-function k. ~30 lines plus the `__eco_strlit$` prefix test |
| H2 | JIT data slices of 2,000 globals in module order | C | `R/EcoUnitLowering.cpp:262-275`; `J/EcoJITLink.h:68`; `J/EcoLazyEngine.cpp:798-830` [V] | LL (data slices) | Add or remove one global: every later slice | **blocker** (data only) | Bucket globals by hash of symbol, or by owner module. ~40 lines |
| B1 | Bytecode tables in first-use order | B | elm-mlir `StreamEncode.elm:8-13`; `C/GenerateMlir/Backend.elm:385-505` [V] | BC | Any new string, type or attr: every later function's bytes | blocker **for per-function bytecode caching only** | Cache per-function text or op trees, or encode one module per unit (medium–large) |
| B2 | AOT LPT partitions; partition count from machine and function count | C | `R/EcoSplit.cpp:733-784`; `R/EcoBackend.cpp:1094-1107` [V] | O | Any edit: nearly all partitions | blocker for AOT reuse (no cache exists) | Use the JIT unit plan and key for AOT (medium–large) |
| E1 | **AbiCloning layout-group representative = first instance in SpecId order.** Its symbol is stamped as `_fast_evaluator` (and `_capture_abi`) at every singleton call site of the member | E | `C/MonoOpt/AbiCloning.elm:310-327` (SpecId walk), `:575-633` (`joinGroup`), `:2889-2913` (`Stamp g.rep`) [V]. Lowered to a direct call of that symbol: `R/Passes/EcoToLLVMClosures.cpp:2677` [V] | T, BC, LL, O | A new instance of the member, at the same layout and earlier in SpecId order (SpecIds shift for 49 % of nodes on a mid-graph edit), renames the target at every site of the group. Fan-in [V]: 36,888 stamps over 15,535 targets in 16,193 functions; most targets have 1–3 sites, the maximum is 600 (`Bytes_Encode_F64`). e1 and e2 flipped none | **degrades** (the worst order-dependent fact) | Elect the least `StableNames.symbolOf` (~10 lines). It still flips when a smaller sharer appears, so the representative becomes a per-member fact in the key |
| E2 | Group unanimity: one instance with another capture layout or fingerprint un-stamps the whole group | E | `AbiCloning.elm:597-622` [V] | T…O | Every site of the member, program-wide | legitimate, non-local | Key sites on a digest of the member's instance set |
| E3 | Kernel forwarder = `List.minimum` SpecId | A/E | `AbiCloning.elm:1807-1820`, `:3214-3236` [V] | T…O | Every PAP or local-variable site through that kernel at that layout | degrades | Least symbol (~10 lines) |
| E4 | Unique-spec match: a second spec of g at the same layout turns sites `PsAmbiguous` | E | `AbiCloning.elm:3410-3450`, `:790-802` [V] | T…O | Every local-variable or PAP site resolved to g | legitimate, non-local | Key on g's spec-set digest |
| E5 | **sret greatest fixpoint capped at 31 passes, updated in place in SpecId order.** If it does not settle, the **whole program** falls back to the least fixpoint, which is capped at 7 passes and depends on order | E | `C/GenerateMlir/Backend.elm:749-757` (switch), `:784-810` (`iter >= 30`), `:824-857` (`iter >= 6`) [V]; on by default (`C/Config.elm:817-820`) | T…O (`$sret` workers and callers) | Normally only callers along call chains. But a reorder that pushes convergence past 31 passes flips every sret member program-wide | degrades (latent, global switch) | Iterate a worklist to the fixpoint with no cap; a greatest fixpoint is order-free (~30 lines) |
| E6 | psplit: Jacobi passes capped at 5 | E | `Backend.elm:1101-1111` [V] | T…O | Members on call chains longer than 5; order-free | legitimate | Drop the cap, or make it callee-decided |
| E7 | CafHoist owner = least-symbol referrer; `k` = ordinal among the owner's hoists | E/F | `C/MonoOpt/CafHoist.elm:358-455` [V] | T…O | A new sharer with a smaller symbol renames `<owner>_hoist_k`, its `__eco_caf$` slot, all referrers, and the k of both owners' other hoists | degrades | Name by content: `hoist_<H(zeroRegions body, type)>`. No owner needed; sharing is already keyed by that body (`:49-55`). ~20 lines |
| E8 | CafHoist global budget `maxHoists` = 8192, first come in SpecId order | E | `CafHoist.elm:74-75, 889-898`; `Config.elm:811` [V]; whether it binds on the self-compile is not measured [I] | T…O | Once it binds: everything after the edit in SpecId order | degrades (latent) | A per-owner budget, or none (tiny) |
| E9 | CafDedupe canonical = smallest SpecId | E | `C/MonoOpt/CafDedupe.elm:18, 196-210` [V] | T…O | All references to the class | degrades (**off** by default) | Least symbol (tiny) |
| E10 | NullableMaybe drops the first error in `LayoutMap` insertion order, which is the SpecId walk | E | `C/MonoOpt/NullableMaybe.elm:154-210`; `IR/Mono.elm:773-783` [V by agent] | T…O | Every use of the affected type (rare) | degrades (rare) | Sort candidates by stable type key (tiny) |
| E11 | μ-tie = smallest member id; member ids in first-mint order; `number` taint from earlier items | E | `C/Monomorphize/Solver/Monomorphize.elm:4003-4012`; `Engine.elm:2181, 3499` [V mechanism] | spec keys, so symbols | Specs in recursive spirals; residual number vars | degrades | Compare by stable member key; scope taint to the owner (as `09-…` says) |
| C1 | Unit module keeps source-module order. Wrappers, sat entries, evaluator descriptors and literals are pushed to the module front in first-demand order, and the digest prints that order | C | `R/EcoSplit.cpp:1124-1125, 604`; `R/Passes/EcoToLLVM.cpp:548-558`; `J/EcoUnitDigest.cpp:113-115` [V] | LL key | An edit that changes which function first demands a shared wrapper reorders the declarations of many units, with identical content | degrades | Sort members and declarations by name in `buildModuleFromRoles`, or digest in canonical order (tiny) |
| C2 | JIT unit plan: DFS pre-order from `__eco_init_globals` and `main`, then by name; greedy certain-callee capture under a 1,024-op cap. The `owned` member order is in the request key | C | `R/EcoUnitPlan.cpp:335-452`; `J/EcoUnitLoweringKey.cpp:139-157` [V by agent; header V] | LL key | A new call edge early in DFS order, or a callee crossing the cap, moves functions between units. Usually local, but unbounded [I] | degrades | One function per unit with grouping at link time, or grouping by dominating sole caller with name tie-break (medium) |
| C3 | Text-mode MLIR (`--text-mlir`, `ECO_TEXT_MLIR=1`): the parser gives each op a `file:line:col` location and the digest prints it | C | `J/EcoProgramLoader.cpp:169`; `J/EcoUnitDigest.cpp:115` [V flag; parser behaviour I] | LL key | One inserted line changes every later unit's key | blocker in text mode only | Strip locations to unknown after parsing, or digest without debug info (tiny) |
| D1 | Solo-callee inline stamp: a gc-leaf function with exactly one direct caller gets `function-inline-threshold=15225` | D/E | `R/EcoSplit.cpp:425-465, 612-622` [V] | LL, O | A second caller anywhere flips the callee's unit and every unit holding a leaf copy of it | legitimate, count-based | Accept it, or turn it off in incremental mode (tiny) |
| D2 | Leaf (≤128 ops, transitive) and `$cap` import copies put callee bodies into the caller's unit; −O2 inlines them | D | `R/EcoSplit.cpp:1102-1116` [V by agent] | LL, O | Editing a small, widely used helper invalidates every transitive caller unit | legitimate (real dependency) | Cap the depth, or turn imports off at −O0/−O1 (knob exists) |
| D3 | `eco-cap-budget` (transitive), `eco-cap-top`, `eco-cap-covered` (an address taken anywhere), gc-leaf poison fixpoint. Declarations copy all of these attributes into importers | D/E | `R/Passes/EcoCapHoistPlan.cpp:25-33`; `EcoCapHoistCore.h:166-187`; `EcoGcFreePropagation.cpp:15-30`; `R/EcoSplit.cpp:641-648` [V] | LL, O | A size change in a leaf changes the budgets of all transitive callers. An address taken in unrelated code un-covers a function and cascades upward | legitimate, wide | Bucket budgets (powers of two); copy into declarations only the attributes the backend reads (small) |
| D4 | `eco-list-chunks` module flag, set whole-program | B | `R/EcoSplit.cpp:536-545, 662-686` [V by agent] | LL key | The first or last use of `eco_enable_list_chunks` changes **every** unit | degrades (rare, global) | Per-function attribute (small) |
| D5 | `__eco_init_globals` lists the rooted globals in module order | B | `R/Passes/EcoToLLVMGlobals.cpp:599-670` [V by agent] | LL, O (unit 0) | Any added or removed global: one unit (unit 0) | cosmetic | Self-registering roots in a section or `init_array` (medium), or accept |
| D6 | Cross-function LLVM IPO inside an AOT partition (inliner, function-attrs, IPSCCP, ConstantMerge, GlobalDCE); locals are external-hidden | D | `R/EcoBackend.cpp:601-652, 5653-5660, 5739-5747` [V by agent] | O | Within a partition: inlining and attribute inference cross functions | legitimate (B2 dominates) | — |
| A1 | Lifted lambdas, `_tail_` and `_lazy` functions: the SSA base continues the previous function's `nextVar` | A | `C/GenerateMlir/Lambdas.elm:245-247` [V]; context threaded through `:118-133` | T only (bytecode stores no SSA names) | Any op added anywhere renumbers every lambda emitted after it | cosmetic for bytecode and objects; blocker for a text cache | Drop `ctx.nextVar` from the max (1 line) |
| A2 | Local-name counters for the whole run: `mono_inline_N` (`C/MonoOpt/InlineSimplify.elm:2853,2886`), `mono_cse_N` (`Cse.elm:476`), `$ka<N>` (`Solver/Translate.elm:3168`), `_kv<N>` (`PreMono/TypedKernelValues.elm:739,866`), `_eta<N>` (`PreMono/EtaExpand.elm:2012`), `_pi<N>` (`PreMono/InlineSimplify.elm:1848`), `_h62ar<specId>_<i>` (`MonoOpt/InlineSimplify.elm:841`) | A | as listed [V by agent] | T only, through `"%" ++ name` on parameters and captures | Later functions' parameter names | cosmetic (text) | Alpha-rename per spec before codegen (medium), or reset counters per node (small each) |
| C4 | Emission order = SpecId order; lifted functions go in the trailer (all nodes first, then lambdas in reverse queue order) | C/F | `C/GenerateMlir/Backend.elm:38-43, 309-310, 398-399`; `Lambdas.elm:66-133` [V] | T, BC; downstream only through H2, C1 and B2 (module-order consumers) | Insert mid-graph: 49 % of ops change index, 0 relative moves (e1, e2) | cosmetic once H2, C1 and B2 are fixed | Sort nodes by symbol at emission (small), or leave it |
| A3 | Port registration in discovery order; effect managers in `Set` order | B | `C/GenerateMlir/Functions.elm:243-378`; `Solver/Translate.elm:1221-1228` [V by agent] | T…O, one function `__eco_register_ports` | Adding a port: that one function | cosmetic | Sort by port name (tiny) |
| A4 | `_closure_kind` falls back to a first-stamp counter for members without a hash, and always under the Subst engine | A | `C/MonoOpt/AbiCloning.elm:3103-3116`; `Subst/Monomorphize.elm:306` [V by agent] | T, BC (unread; not emitted on the self-compile) | — | cosmetic | Fill `lssMemberHashes` in Subst too |
| A5 | `_census_id` dense ranks | A | `C/GenerateMlir/CtorCensus.elm:234-250`; `Ops.elm:338` [V by agent] | T (only with `repr.census`) | — | cosmetic (diagnostic) | — |
| G1 | JVM `P<i>` packing in module order (B3); `~n<index>` long-name suffix = symbol-map index (`R/jvm/EcoToJvmClosures.cpp:591`); `eq$<id>` = densified type rank (`EcoToJvmEquality.cpp:643`) | G | [V] | jar | Any insertion changes almost all classes; any new type renumbers `eq$` | blocker **if** the JVM were cached per unit | Hash-bucket classes by symbol; `eq$<typeKey>`; `~n<H(sym)>` (medium) |
| G2 | JVM literal fields `$s<k>` and `$lits<j>`, and outline helpers `~lt<n>` | G | `EcoToJvmHeap.cpp:104-148`; `EcoToJvmList.cpp:780-827`; per-class `OutlineState` (`EcoToJvmModule.cpp:90`) [V] | jar | Local to the class, but class membership is positional (G1) | follows G1 | — |

**Checked and clean** [V]:
- **Names derived from the owner or the content:**
  - spec, lambda and `_tail_`/`_lazy` symbols;
  - `__eco_caf$` and `__eco_cafs$<sym>`;
  - the `$cap`, `$sret`, `$psplit` and `$hashed` suffixes;
  - closure wrappers `__closure_sat_<target>_n<k>` and `__eco_evaldesc_<wrapper>`;
  - template helpers.
- **Local to their type:** ctor tags (declaration index, `C/IR/Runtime/CtorTag.elm:191`), field indices (`C/GenerateMlir/Types.elm:410-430`) and logical types (`"custom:<tag>:…"`).
- **Inter-unit calls by name:** they go through `__eco_slot.<name>` (`R/EcoBackend.cpp:944`). The JIT stub and slot index is module order, but the stub block is never cached.
- **Kernel declarations:** a `Dict`, so sorted.
- **Module flags `eco-reach`, `eco-gcfree-plan`, `eco-cap-plan`:** they encode settings, not program content (`R/Passes/EcoReachability.cpp:176-179`).
- **No front-end locations:** `Loc.unknown` only.
- **No DWARF.**

## 3. Whole-program facts (E) a unit's key or cutoff slice must include

What must be in the key:
1. **Own identity:** the spec key, the LSS-annotated type (set contents by stable member key), and the config hash tokens.
2. **Callee summaries:** signature and arity, node kind, `CallInfo` shape, sret and psplit membership with their layouts, `$hashed` promotion, const-thunk and arity-0 forms (`Backend.elm:130-151`), and null-word or null-cons forms.
3. **Bodies copied into the unit:**
   - inlined callee bodies (post-mono inliner: per caller, threshold 10, at most 4 rounds; local);
   - bodies reified by BytesFusion (transitive);
   - leaf and `$cap` import copies (D2).
4. **Per type touched:** the representation digest. That covers EraseWrappers, NullableMaybe word, TaggedUnions forms, KernelVisible, ctor shapes and layout, and the type descriptor's `shape_hash`.
5. **Per lambda-set member at singleton sites:**
   - the blocked bit;
   - each layout group's representative symbol and `_capture_abi` (E1);
   - unanimity (E2);
   - `setArity` (MemberArity);
   - the member's origin.
6. **Per global called through a local variable or PAP:** the spec-set digest, or just "the unique match is X" (E4). Per (kernel, layout): the forwarder chosen (E3).
7. **Hoists referenced:** symbol and body. With content names this reduces to the body.
8. **Backend attributes per callee:** gc-leaf, `eco-cap-budget`, `eco-cap-top` and `eco-cap-covered`, the solo stamp, and the `eco-list-chunks` mode (D1–D4).
9. **The sret mode bit** (greatest fixpoint vs fallback), until E5 is fixed.

**Facts whose computation depends on order or count in a non-local way:**
- **Order-dependent:**
  - E1, the representative is the first instance in SpecId order;
  - E3 and E9, the minimum SpecId;
  - E5, the 31- and 7-pass caps on Gauss–Seidel passes in SpecId order;
  - E8, the SpecId-order budget;
  - E10, `LayoutMap` insertion order;
  - E11, member-id mint order and number taint.
- **Dependent on count or a whole set** (order-free, but any new instance anywhere can flip them):
  - E2, E4 and D1 ("exactly one");
  - D3, `eco-cap-covered` ("no address taken anywhere").
- **Corrections to `08-dependency-relation.md`** (per the scan):
  - Staging now has no global vote (`C/MonoOpt/Staging.elm:44-67`).
  - No inliner has a "called once program-wide" rule.

## 4. Experiments, for when the machine is free

Run in a copy, with `flock` as in `experiments/build-eco.sh`.

1. **H1 (do this first).**
   - Program: 3 modules, about 30 functions, half with string literals and one string `case`.
   - Edit: add one literal to the function that is first in module order.
   - Diff: per-function `ecoc --emit=mlir-llvm` output, split with a `bodydiff.py`-style splitter (`/tmp/stable-ids/scripts/bodydiff.py`, adapted to `llvm.func`). Expect every later literal-bearing function to differ only in `__eco_str_N`.
   - Then run `eco-run` twice with `ECO_RUN_CACHE_REPORT=<file>` and count `hit` and `miss` lines per unit head.
   - **Caution:** `experiments/x11-compare-objects.py`'s "content-changed" metric ignores symbol and relocation sections, so it **hides H1**. Use its bytes-changed column, or compare relocation target names too.
2. **H2.** Same program, scaled past 2,000 globals (generate CAF-bearing functions). Add one CAF or literal early. Count data-slice misses in the cache report.
3. **E1.**
   - Program: `List.map` with a capturing lambda used at one layout from modules M1 and M2.
   - Edit: add a new user in a module that is discovered earlier.
   - Diff: `_fast_evaluator` values per function in front-end text (`ecoc --emit=mlir` of the bytecode), then per-function `mlir-llvm`.
   - Repeat on the self-compile: count `_fast_evaluator` changes outside the edited functions with `/tmp/stable-ids/audit-scratch/fe.txt`'s grep. e1 and e2 gave 0.
4. **C1/C2: unit membership and key churn.**
   - Self-compile with `ecoc --emit=unit-plan` before and after e1 and e2. Diff unit membership by head name.
   - Then run `eco-run` with the cache warm and the report on. Report misses whose unit content is unchanged after sorting the declarations; those are C1 cases.
5. **E5.** Log the sret pass count and whether it fell back, under `--stats` (add a counter in the copy). Run on the self-compile with the node array shuffled or reversed (an env knob in the copy). It should show order sensitivity of the pass count and of the 7-pass fallback set.
6. **E7.** Two modules sharing the constant `[ (1,"a") ]`. Add a third module whose symbol sorts lower. Diff the referrers' text: expect `_hoist_k` renames.
7. **Object-level re-check of X11.** Rerun `experiments/x11-run-lowering.sh` and `x11-compare-objects.py` with the s4/t2 compiler on edits e1, e2 and X12's e3/e8. This puts numbers on the remaining churn once H1 and C1 are in or out.
