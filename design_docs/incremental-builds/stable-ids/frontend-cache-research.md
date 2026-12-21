# Front-end output caching: what to write, at what granularity, keyed by what, and how to assemble it

Status: read-only research, 2026-12-21. Nothing under `/work` was changed, built or run.

**Sources:**
- the design docs `design_docs/incremental-builds/` (shortened to `IB/`);
- `/tmp/stable-ids/{design,typeinfo-design,blockers-audit}.md` and `meas/RESULTS.md`;
- the `--stats` output in `/tmp/stable-ids/timing/t3/*.stderr`;
- the code.

**Paths:**
- `compiler/src/` is shortened to `src/`.
- `runtime/src/` is shortened to `rt/`.
- The MLIR writer is the `the-sett/elm-mlir` 6.0.0 package (`compiler/elm.json:31`). The copy that was read is at `~/.elm/0.19.1/packages/the-sett/elm-mlir/6.0.0/src/Mlir/`, shortened to `pkg/`.

**Line numbers.** They were read on 2026-12-21. Another agent is editing the tree, so a few may have drifted by some lines.

---

## 0. Recommendation in one page

| Question | Recommendation |
|---|---|
| **Unit** | **One fragment per owner unit.** An owner unit is the spec's *home* module. Large modules and package modules are split into a few **hash buckets by stable symbol**. Everything that is named after an owner spec goes into that spec's unit: lambdas, `_tail_`/`_lazy`, the `_caf` spec, `_hoist_k`, and the `$sret`/`$psplit`/`$hashed` workers. A small **link unit** is regenerated on every build. That gives about 350-600 units. Each unit is a self-contained bytecode module with its own `StreamTables`. Per-spec fingerprints are kept *inside* the unit's metadata for cutoff diagnostics, but the unit is the smallest thing that gets rewritten. |
| **Cutoff** | A **late cutoff**, just before codegen. The whole global phase still runs on every build: mono, representation, inline, Prune, GlobalOpt, and `Backend.buildContext`'s whole-program tables. Then, for each unit, `unitKey = H(stamp, unitId, sorted per-spec slice hashes)`. On a hit, the unit is not generated. This saves the per-node codegen and encoding part of the 9.3 s MLIR phase (the exact split is unmeasured; §2). An earlier cutoff, at mono, needs the per-owner mono driver of IB/04, X7 and doc 10 TL1, which does not exist. |
| **Slice** | The post-GlobalOpt `MonoNode` fingerprint, with every SpecId and LambdaId rendered by its stable symbol. **Plus** the codegen-entry table entries that the node's code reads, for itself and for every spec it references (transitively through inline bodies). **Plus** the representation entries of every layout it touches. **Plus** the stamp (§2.3). Whole-program GlobalOpt decisions are already materialised in the node, so the node fingerprint covers them: `CallInfo` stamps, `_fast_evaluator`, `_closure_kind`, inlined copies, hoists. |
| **Layout** | `eco-stuff/<ver>[/<builddir>]/mlir-cache/<stamp>/{key,frag,man,tmp}`. Fragments are content-addressed by their bytes. Key records are addressed by unit key. One manifest is kept per entry point. Writes are atomic (`Utils.writeBytesAtomic`). Mark-and-sweep GC runs from the last N manifests (§3). |
| **Assembly** | The front end writes an **eco bundle**: one file holding an index plus the per-unit bytecode modules, in sorted unit order. Writing it only concatenates cached bytes. A new C++ loader, shared by `ecoc`, `eco-boot-native`, `EcoNativeDriver`, the JIT loader and `eco-jvmc`, parses each fragment into one `MLIRContext` and splices them into one `ModuleOp`. It deduplicates identical descriptors, kernel declarations and lambdas. Everything after the loader is unchanged. `--text-mlir` stays a single text file, with no cache. |
| **Reproducibility** | Emit in canonical order: units by id, ops by stable symbol. Lambdas and tail functions go into their owner's unit. Per-unit accumulators are reset. A1's `nextVar` carry-over is removed. Ports and managers are sorted. Units are placed by a pure function of the symbol. A clean build writes exactly the bytes an incremental build assembles (§4). |
| **Gate** | (1) clean bundle == warm-cache bundle, byte for byte, over the X1/X12/X13 edit corpus; (2) `--mlir-cache=verify` (regenerate every hit and compare bytes); (3) a shuffle test; (4) a names/slices dump that counts regenerated units per edit (R4); (5) a cache-poisoning test; (6) the bootstrap fixed point on bundles (§5). |
| **Prereqs** | `names.stable` on (the default). `names.typeDescs` **on**: it is off by default, and with the positional `eco.type_table` every unit's types would have to be re-described each build (§2.4, D6). A ≥ 64-bit full-coverage fingerprint hash: `FNV.hash` and `Hash.hashed` are bounded at 256 items and 16 levels, so they are unusable as keys. |

---

## 1. What the existing design docs decided or measured (and what is now stale)

### 1.1 Decisions and measurements that bear on front-end caching

| Doc § | What it says | Bearing |
|---|---|---|
| README; 01 §1-3; X6 | Today's incrementality ends at type checking. A warm no-change build and a one-edit build cost the same, about 43 s to MLIR (mono 25 s, codegen 12.3 s, assign 2.9 s, `.ecot` load 0.6 s). Touching `elm.json` makes the build cold. | The ceiling for any post-check cache. Codegen is the only whole-program phase with a cheap, codec-free artifact. |
| 02 §2, §2.1, §2.2 | **Requester ownership**: a specialization belongs to the module that requests it, and nested requests inherit the root requester. Variants: A, per-requester copies; B, dominator; C, package pool. **Rule K**: a spec is home-owned iff its key equals G's canonical key. Prerequisites: P1, one canonical key per global; P2, stable source-lambda ids. | Ownership is a *mono placement* rule, which needs duplicated specs (+19.5 %, X2). It is **not** needed for caching codegen output: the current single shared spec set can be *grouped* into cache units by a pure function of the symbol (§1.3, Q1). |
| 02 §3 | Flow audit. The global or sideways flows are staging, AbiCloning, sret/psplit gates, CafHoist/CafDedupe, kernel gc-leaf, and symbol counters. | Each one is either materialised into the node (covered by the fingerprint) or recomputed globally in `buildContext` (an entry in the slice). |
| 03 §2-§4 | Options for persistent ids, owner-local numbering and content keys. Type ids: content-hashed, per-unit tables, or a persistent registry. | Superseded by hash names (`design.md` §0, NAME_001) and type descriptors (CGEN_109). |
| 06 §3 | Units are module-aligned. Large modules split by stable hash buckets. Small rarely-edited modules merge. New package instances go to *new* small units. | **Adopted for Q1**, with hash buckets in place of an append-only pool. A pool is stateful, so clean ≠ incremental. |
| 06 §5 | The cheapest first step is content-hashed unit objects in the back end, keyed by the unit's emitted bytes. Declarations with copied facts make the byte hash sound. | Per-unit fragments are the natural key for this. Step C1 below delivers them before any front-end skipping. |
| 08, 09 §5 | After stable names and ownership, the only cross-unit edges are down-summaries, template bodies, unfoldings, a few thin-link hubs and pinned configuration bits. | The slice of §2.3 is the codegen-time projection of exactly these. |
| **10 §1-2** | The thin-link pattern. Per-unit phase, then a summary, then a global solve recomputed in full every build (ms), then a slice and early cutoff per unit. Stable content keys everywhere. The *stamp* is in every key. Slices are *projections*. Read-set validation is used where the slice is not known in advance. A *validate twin* checks the result. | **The model for §2.** The late cutoff is a degenerate thin link: the "solve" is today's whole global phase, and the slice is cut from its result. |
| 10 §1 diagram, §5.1 | "per unit: codegen → MLIR → back-end stage 1 (… EcoUnitSummary)". Stage 1 is keyed by the unit's input bytes plus the stamp. | **Front-end units should be the back end's stage-1 units.** This is the decisive argument against per-function and per-JIT-unit fragments. |
| 10 §5.5 | `__eco_init_globals$u` per unit. The link unit holds `main`, ports and type-graph registration. Kernel artifacts go to a fixed unit. | The link unit of §3. |
| **11 §2 (L3)** | "Per-unit eco-dialect MLIR bytecode (codegen output) + interface/thin-link summaries S2 … **Cache.** Cheap, deterministic, naturally keyed by content hash." Use "fresh `StreamTables`" per unit. Don't cache L2 (post-GlobalOpt Mono): there is no codec and it saves only about 2.2 s. | **Confirms the unit artifact.** Note that L3 is keyed by the *post-GlobalOpt content hash* (§4.3 step 2), which is the late cutoff. |
| 11 §3, §4.1-4.2 | Verifying traces and early cutoff. The hash chain: keys come from small metadata, and artifacts are loaded only on a miss. Commit order: artifact, then summary, then trace (the commit point). Write as soon as each artifact is produced. | The layout and write protocol of §3. |
| 11 §6 | `eco-stuff/<ver>/cache/<level>/<hash>`. Lock-free content addressing plus atomic rename (Eco's lock kernels are no-ops). Magic, length and checksum on every Elm-decoded file: a corrupt `.ecot` segfaults the compiler today. LRU with a size cap. Old stamps are deleted wholesale. Hashing via a C++ or kernel hash (xxh3/BLAKE3), because Eco hashes only Strings. | Reused as is. |
| 11 §7 | Adoption stages A (objects), B (+L4/TL3), C (+L3/TL2: about 35 s per warm edit), D (+per-unit mono: a few seconds). | This document is stage C's front-end half. |
| 11 §8 | Warm == cold byte-identity (an extension of G6), the validate twin, fuzzed edit replays, and cache-poisoning tests. | Reused in §5. |
| X1 | Bytecode drops local names. Text MLIR does not (class B counters). Cache keys must be name-insensitive. Definition-module ownership fails for packages (a new `Dict` instance dirties the 9.5 % `Dict` unit). | Fingerprints must not include whole-run counters (§2.3). Package modules are split into hash buckets (Q1). |
| X4, X5 | Module-aligned units (272 with requester attribution) cost no runtime. The median unit takes 0.63 s to lower and the maximum 27.5 s (`Lexer.Primitives`, 4,111 functions). There is no per-unit overhead at about 300 units. | Unit count and size targets. |
| X11 | Per-unit objects are deterministic. Under stable names at most 5 of 272 objects change per edit. | What the front-end fragments eventually feed. |
| **X13 §1-§5** | A keyed fact database. A slice is, per owned instance: symbol, body hash, gc-leaf, budget, inline-once, lambda names, tail names, and type ids. Per call: callee symbol and *projected* facts, plus the inlined body hash and copied lambda names. Strata 1-4 are re-solved every build. Over 11 edits, stable names dirty **0-14 of 312 units**, against 0-293 with counters. The R4 locality gate: diff a names dump between builds. | The slice definition of §2.3 is X13's slice made concrete for codegen. R4 is gate (4). |

### 1.2 Out of date because of the stable-ids and type-descriptor work

| Doc | Stale statement | Now |
|---|---|---|
| 11 §1 table | "Stable naming: designed; not implemented" | Implemented (NAME_001). `names.stable` is on by default, with token `nst=0` when off (`src/Compiler/Config.elm:1966`). The self-compile census shows `legacySymbols=0`, `lambdaSymbols=38441`, `typeKeys=10549` (`t3/descs-r1.stderr`). |
| 03 §2.1, §3 | Append-only persisted ids; a pool with persisted ids | Rejected for hash names (`design.md` §0 and R-list). The only remaining positional things are the type table (when typeDescs is off) and emission order. |
| 03 §4; 10 §5.5; 11 §5.1 (old text) | Type ids are a dense table index | Descriptors `__eco_type_<A>_<B>` (CGEN_109). They are **off by default**: `ntd=1` when on (`Config.elm:1969`). The default "keys" arm still emits one positional `eco.type_table` in the trailer. |
| 01 §2; 11 §1 | "No Mono, GlobalOpt, MLIR or object cache exists; `ObjectCache.h` is unused" | The JIT has an object cache: `EcoRunCache`, keyed by the BLAKE3 digest of each post-pipeline unit (`rt/jit/EcoRunCache.cpp:311-318`, `EcoUnitDigest.cpp:110`), opt-in with `--cache-dir`. AOT and front end still have none. |
| 01 §3; X6 | Codegen takes 12.0-12.3 s; there is no representation phase | `--stats` (t3, descs) shows MLIR codegen **9.3 s** (keys 8.8 s), a new **representation** phase of 1.6 s, mono 24.5 s, inline 0.64 s, GlobalOpt 1.3 s. |
| 10 §2 "Members" | `l\|raw` becomes (defining global, lambda index) | Implemented as `S(raw)` = `<holder>#<ordinal>` (`design.md` §2.1). |
| 10 §4.3 | sret cap 30 / fallback 6 | Today the caps are 31 and 7 passes (`src/Compiler/GenerateMlir/Backend.elm` sret section; blockers E5). |
| 02 §3 | Kernel declaration gc-leaf is "OR-merged across call sites" (global) | It is a function of the symbol (`KernelFacts.lookupSymbol`, `src/Compiler/GenerateMlir/Context.elm:1083-1140`). The OR remains but is order-free. |
| 02 §3; 03 | AbiCloning kind ids come from a global counter | They are member-key hashes (design S5). A counter fallback exists only for members without a hash (blockers A4). |
| 08 | Staging has a global vote; an inliner has a "called once" rule | Neither is true (blockers §3, corrections). |
| 10 §7 | EmitPlan (front-end reach/cap/gc-free) | Retired 2026-10-07 (memory). Back-end facts stay in C++. |
| 11 §2 L3 size | "13.4 MB today" | 16.98 MB (keys) or 17.87 MB (descs) on the self-compile (RESULTS A1). |

### 1.3 The key observation that simplifies Q1

Stable names already encode an owner for every *derived* entity, but not for specs:

| Entity | Implemented symbol (NAME_001) | Owner derivable from the symbol or registry |
|---|---|---|
| Spec | `<Mod>_<name>_$_<H>` | The **home** module, via `Global home _` in `registry.reverseMapping`. Not the requester. |
| GO CAF | `<ownerSym-with-_caf>` | The owner spec |
| CafHoist | `<ownerSym>_hoist_<k>` | The owner spec (least-symbol referrer; blockers E7 notes it can flip) |
| Lambda | `<ownerSym>_lambda_<k>` | The owner spec (`StableNames.lambdaSymbols`, `Backend.elm:164-171`) |
| `_tail_` / `_lazy` | `…$<k>$<enclosing>` | The enclosing function |
| `$sret`/`$psplit`/`$hashed`/`$cap` | `<sym>$…` | The spec |
| Type | `__eco_type_<A>_<B>` (descs) | None: structural. Shared by every user. |
| Kernel decl | `Elm_Kernel_*`, `Eco_Kernel_*` | None. A pure function of the symbol. |

So a pure `unitOf : symbol-or-spec → UnitId` exists **without changing monomorphization**. Placement does not affect generated code, only cache granularity, so any deterministic grouping is sound.

---

## 2. Question 2 first: what is recomputed and what is cached, phase by phase

(Q1 depends on where the cutoff sits, so this comes first.)

### 2.1 The pipeline today, with timings

The timings are a cold self-compile, `t3/descs-r1.stderr` (descs arm). The other arms are within ±0.5 s (RESULTS A1).

| # | Phase | Code (file:line) | Time | Whole-program? | Can it be cut off per unit? |
|---|---|---|---|---|---|
| 0 | dependency check | `Builder/Generate`/`Make.elm:444` | 0.14 s | — | — |
| 1 | parse / check / build | `Builder/Build.elm`. Per module: `.eci`/`.ecot`, mtime plus `lastChange`/`lastCompile` (`:1229-1247`), interface `/=` (`:2101-2106`) | 20.3 s cold, **0.05 s warm** (X6) | no | **Already incremental** |
| 2 | typed-graph load and merge | `Builder/Generate.elm:795-819` `buildMonoGraph`: `loadTypedObjects :610`, `streamLoadAndMergeCached :745`, `GraphAssembly.addTypedLocalGraph :168`, `buildMonoGraphFromMerged :879` | 0.6 s warm (X6); not timed separately | yes (merge) | Not worth it (X6, X8) |
| 3 | prepareRoot / assign ids, then preMono (AliasForward, EtaExpand, TypedDebugValues, TypedKernelValues, PreMono inline) | `Pipeline/Steps.elm:146, 198-253`; `Generate.elm:915` | assign about 3.0 s + preMono 0.3 s (X6). Not separate stats lines today. | yes (run-wide supplies) | Needs per-definition-relative ids (03 §2.2). Not now. |
| 4 | monomorphization (Solver + LSS, settles, Prune inside) plus checks | `Steps.elm:292-356`; `Generate.elm:1004` | **24.5 s** | yes: demand from `main`, LSS joins and settles, taint | **Early cutoff impossible today.** Needs the per-owner driver, rule K (P1/P2), owner-scoped settles (X7c: ⊤ at no cost), taint (10 §3.5), and a Mono codec or a server (05, X8) |
| 5 | representation (EraseWrappers, NullableMaybe, Representation, TaggedUnions) | `Steps.elm:393`; `Generate.elm:1066` | 1.6 s | yes (meets over all uses) | No. Cheap, and its results are per-layout tables that go into slices. |
| 6 | inline + simplify, knownCtorCase, Prune | `Steps.elm:723, 756, 774`; `Generate.elm:1106` | 0.64 s | caller/callee, local | Not worth it (11 §2 L2) |
| 7 | GlobalOpt (wrap, Staging, LetGroup, **AbiCloning**, MemberArity, clearLss, CallInfo, Borrow) + CSE, CafDedupe, **CafHoist** | `Steps.elm:887-1008`; `MonoOpt/GlobalOptimize.elm:202`; `Generate.elm:1655` | 1.3 s | yes: E1-E11 order and count facts (blockers §2) | No (TL2a/b/c would be needed). Its *results* are written into nodes, so the late fingerprint covers them. |
| 8a | **codegen-entry tables** (`Backend.buildContext`): signatures, ctor/nullCons/constCtor, **sret and psplit fixpoints**, hashed, ConstThunks, ListTemplate, lambdaSymbols, `checkUnique`, inline bodies, census | `GenerateMlir/Backend.elm:101-181` | part of the 9.3 s; **unmeasured** | yes (fixpoints over all specs) | No. Recomputed every build: these are the "thin-link solve". |
| 8b | **per-node codegen**, then lifted lambdas, then trailer (registerRuntimeTypes, main, kernel decls, types) | `Backend.elm:197-208, 248-285`; `Lambdas.elm:55-133`; `Functions.generateNode` | rest of the 9.3 s | per node, plus accumulators | **Yes: the late cutoff** |
| 8c | bytecode encoding and write | `Backend.elm:385-505`; `pkg/Mlir/Bytecode/StreamEncode.elm:94-263`; `IO.writeBytes` (not atomic) | part of the 9.3 s; unmeasured | global tables (B1) | Yes, per unit, with fresh tables |
| 9 | back end | `EcoNativeDriver`/`eco-boot`/JIT | about 54 s on 12 cores (RESULTS A2) | yes (pre-split closed-world passes) | Doc 10 TL3. Out of scope here. |

**Gap to close first (step C0).** The 9.3 s needs sub-timers: `buildContext` (with sret, psplit, ConstThunks and lambdaSymbols separately), node generation, `processLambdas`, trailer, `collectAndEncodeOps`, `assembleModule`, and write. The saving from the late cutoff is node generation + lambdas + the encoding of clean units, **minus** fingerprinting and slicing. If `buildContext` turns out to be large (the sret/psplit fixpoints iterate over all nodes up to 31/7 passes), the cache saves correspondingly less.

### 2.2 What must be re-solved globally every build

With only a late cutoff, all of phases 2-8a. Warm, that is about 0.6 + 3.3 + 24.5 + 1.6 + 0.64 + 1.3 + (8a) ≈ **32 s + 8a**. Phase 8b/8c, at most about 9 s, becomes "dirty units only".

**Estimated warm one-edit time to the bundle: about 33-35 s.** Today it is about 41 s, so this matches 11 §7 stage C's "≈ 35 s". The large remaining lever is mono (24.5 s), which needs stage D.

### 2.3 The slice: what must be in a spec's input hash so that an unchanged hash guarantees unchanged MLIR

**Placement in code.** It is computed in a new `Backend.streamMlirUnits` (replacing `streamMlirBytecode`, `Backend.elm:385-406`) right after `buildContext` (`:395`). This is the "late cutoff just before codegen". It is driven from `Builder/Generate.elm:2213` (`writeMonoMlirStreamingBytecode`), which is called at `Terminal/Make.elm:638, 739, 842`.

What codegen of node `s` (and of the lambdas and tail functions it queues) can read, from the `Ctx.Context` fields (`src/Compiler/GenerateMlir/Context.elm:312-346`) and `buildContext`:

| # | Slice component | Source | Why it is needed |
|---|---|---|---|
| 1 | **Fingerprint of the post-GlobalOpt `MonoNode` s.** All constructors and all fields codegen reads, including `CallInfo` (fast-evaluator and capture-ABI stamps, E1-E4), closure infos and captures, deciders and jumps, `MonoType`s with LSS annotations, and literals. Every `MonoVarGlobal specId` is rendered as `symbolOf specId`. Every `LambdaId` is rendered as its stable lambda symbol. | `Mono.elm:3648-3760` | Everything GlobalOpt decided whole-program is stamped into the node. The fingerprint therefore covers AbiCloning, inlining copies, CafHoist and CSE without a separate fact. |
| 2 | Own identity: `symbolOf s`, `unitOf s`, "is `entryMainSpec`" | `registry.symbols`, `Ctx.entryMainSpec` | Function names, and main handling |
| 3 | Own codegen-entry rows: `sretPromoted[s]`, `psplitPromoted[s]`, `hashedPromoted[s]`, `arity0BySpec[s]`, `ctorBySpec[s]`, `nullCons`/`constCtor`, `listTemplates[s]` | `Backend.elm:107-181` | Which workers and shims are emitted, and the CAF and constant forms |
| 4 | **For every spec r referenced** by the node (and, transitively, by any inline body pulled in): `symbolOf r`, `signatures[r]`, `ctorBySpec[r]`, `arity0BySpec[r]` (including the ConstThunk folded body's fingerprint), `sret[r]`, `psplit[r]`, `hashed[r]`, `listTemplates[r]` | as above | Call forms (`$sret` multi-result, `$psplit` split args, constant inlining, list templates). This is the codegen half of 09 §5's down-summaries. |
| 5 | `inlineBodies[r]` fingerprint for every r whose body codegen inlines (BytesFusion encoder/decoder fusion) | `Ctx.withInlineBodies` (`Backend.elm:163`); `MonoInlineSimplify.buildBodyLookup` | 10 §4.1 "BytesFusion final bodies: down-body". Recurse into the references of the inlined body. |
| 6 | **Per layout key reachable from the node's types:** `ctorShapes`, `printShapes`, `erasedKeys`/erasable, `nullable`, `tagged`, ctor-census row | `Context.TypeRegistry` (`:382-396`); `repr` | Heap layouts, field indices, null forms. Under typeDescs, the descriptor content of every type it registers. |
| 7 | Stamp | §3.4 | Config meaning, compiler build |

**What is *not* needed:**
- callee bodies, except inline bodies (5);
- SpecIds and LambdaId uids: they are rendered by symbol;
- type-registration order: it is not emitted with typeDescs on.

**Exactness: static over-approximation, not a recorded read set.** Many context lookups are pure functions that do not return the context. About 180 read sites over `ecoConfig`, `typeRegistry`, `registry`, `sretPromoted`, `psplitPromoted`, `ctorBySpec`, `nullable`, `tagged` and others (grep count). So recording the actual reads would mean threading the context through all of them.
- Recommended instead: compute the slice **statically** by one `MonoTraverse` fold per node, collecting referenced specs and layout keys, closed transitively through inline bodies and ctor field types.
- Make it exact by the **validate twin** (`--mlir-cache=verify`, §5).
- An under-approximation shows up as a verify mismatch and never as a silent miscompile in CI.

**Fingerprint function.**
- `FNV.hash` and `Hash.hashed` **must not be used**. Both are bounded at 256 items and 16 levels (`system-kernel/src/Eco/Kernel/FNV.js` header, `Hash.elm` docs), and FNV is 32-bit on JS. A collision there is a silent stale reuse.
- `StableHash` (`src/Compiler/Core/StableHash.elm`) is full-coverage and portable, but it is per-character `modBy` arithmetic (52 bits). It is probably too slow for every node of every build.
- **Recommendation:** a gc-leaf kernel that hashes a `Bytes` buffer or a list of strings and ints with xxh3-128 or BLAKE3, with a JS twin. Feed it from a one-way `MonoNode → Bytes` fingerprint encoder.
  - The encoder is one-way, so no decoder is needed.
  - `Monomorphize/Diff.elm:248-360` `serNode`/`serExpr` is a deliberately *partial* precedent and **not** reusable: it drops `CallInfo`, deciders and captures.
- Cache keys need **not** be equal across hosts. The cache is per stamp, and the stamp includes the compiler build.

**Class B local names** (`mono_inline_N`, `mono_cse_N`, `$ka<N>`, `_kv<N>`, `_eta<N>`, `_pi<N>`, `_h62ar<specId>_<i>`; `design.md` §12, blockers A2):
- They are whole-run counters inside nodes. A fingerprint that includes them is *sound*, but it gives spurious misses whenever an unrelated edit shifts the counters.
- Bytecode carries no SSA names (X1), but whether *no* local name ever reaches bytecode is unverified.
- **Recommendation:** reset those counters per node (each is small, blockers A2), or add a per-spec alpha-renaming pass before codegen (`design.md` R10). Do not alpha-normalise only in the fingerprint unless verify mode proves the bytecode invariant.

**Is the late cutoff sufficient and cheap?**
- *Sufficient for correctness:* yes, with the components above plus verify mode. The rest of the program reaches a function's MLIR only through rows 1-7 (`Backend.elm:7-43` says so: whole-program knowledge enters codegen only through `buildContext`'s tables).
- *Cheap:* unknown until measured.
  - Fingerprinting about 53k pre-prune or about 46k live nodes plus their slices is one more traversal of the final graph. It is likely 0.3-1.5 s in native Elm.
  - **Go/no-go:** fingerprint plus slice must be at most 15 % of node codegen, measured in step C3.

**Where an earlier cutoff would sit, and what it lacks:**

| Cutoff | Where | Missing |
|---|---|---|
| Skip GlobalOpt per unit | `Generate.elm:1655` (`runGlobalOptPhase`), `Steps.globalOptCore :887` | Per-unit GO; TL2a (AbiCloning join), TL2b/c (sret/psplit) of 10 §4; fixing the E1-E11 order-dependent elections; a Mono codec for post-GO nodes. It saves at most about 3.5 s (repr + inline + GO). **Not worth it** (11 §2 L2). |
| Skip mono per owner | `Steps.monomorphizeEntry :300` → a per-owner driver | Requester ownership by key (02 §2.2 P1/P2); owner-scoped settles (X7c option b) and taint (10 §3.5); LSS joins scoped to the owner; a Mono codec (05: "nothing post-mono can be serialized") or a server (X8); TL1. This is stage D (11 §7), and it is the one that attacks the 24.5 s. |

---

## 3. Question 1: the unit of front-end output caching

Self-compile sizes:
- 58,897 `func.func` ops (14.2k of them lambdas in the s2 dump);
- 1,463 `eco.global` ops;
- 10,549 types;
- about 340 source modules (X13: 341; 311 owner modules);
- 53,276 specs named before prune (`NAMES` line);
- output 17.87 MB of bytecode (descs) and about 100 MB as text (`/tmp/stable-ids/loc/s2-b.txt`, 102 MB, is the self-compile reprinted).

### 3.1 Evaluation

| | (a) one fragment per spec, content-addressed | **(b) one fragment per owner unit** | (c) one per JIT/backend unit | (d) single file re-assembled from a per-function store |
|---|---|---|---|---|
| Entries | about 70k (59k functions + 1.5k globals + 10.5k types; or per spec with its lambdas and CAF about 46k) | **about 350-600** (home modules, plus hash buckets for big and package modules, plus pools, plus the link unit) | The JIT has about 1-2k units at the 1,024-op cap (`rt/codegen/EcoUnitPlan.h:82`). AOT partitions are LPT, machine-dependent (`EcoBackend.cpp:1094-1107`). | about 59k op or text entries + 1 output |
| Bytes | Each fragment is a standalone bytecode module carrying its own string, dialect and attr/type tables (`pkg/…/StreamEncode.elm:94-102, 220-263`). Probably 150-400 B of overhead each, so roughly 2× the 17.9 MB, plus 70k inodes. | 17.9 MB + per-unit table duplication: **+10-20 %** (11 §2 estimate: 15-16 MB against 13.4 MB). About 50 KB per unit on average. Descriptor duplication is extra (D6). | — | Op store: needs a `MlirOp` codec, which does not exist. Text store: about 100 MB. The output is rewritten whole (17.9 MB) every build. |
| Rewrite per edit | Tens of entries | **Dirty units only:** 0-14 of 312 in the X13 model, at most 5 of 272 at object level (X11). About 27 ms median codegen per unit (9.3 s / 340); with buckets of at most about 500 functions, the worst case is about 100 ms. | — | The dirty specs are regenerated, but **all 59k are re-encoded or re-serialised**. Encoding is part of the 9.3 s (unmeasured). |
| Assembly | 70k modules to merge. The back end parses 70k bytecode headers (seconds), or the front end re-encodes (impossible without a codec). | Concatenate about 500 cached byte blobs into the bundle (tens of ms). The back end parses about 500 modules, which can be done in parallel. | Not computable in the front end: units are cut from the LLVM-dialect module *after* the closed-world pipeline (`rt/jit/EcoProgramLoader.cpp:173-195`), by DFS order with a cap (blockers C2). | Re-encode whole, or text concatenation followed by a slow text parse. |
| One owner per entity | Trivial (symbol = entry) | By `unitOf` (§3.2). Shared things (descriptors, kernel declarations, re-queued lambdas) are deduplicated at merge with an equality check. | — | Trivial |
| Fit with back-end per-unit caching | Poor: too fine. It has to be regrouped. | **Matches** 10 §1 and §5.1 (stage-1 key = unit input bytes + stamp) and 06 §5. X4/X5/X11 measured module-aligned units as free and reusable. | Would need the whole-program pipeline first, so there is nothing to gain in the front end | None: the back end still sees one module |
| Verdict | Reject as the *storage* unit. Keep per-spec fingerprints *inside* (b)'s metadata. | **Recommended** | Reject | A fallback only if the back end cannot change. It saves less, and the encode cost still has to be measured. |

### 3.2 `unitOf`: exactly one owner for each entity

`unitOf` is a pure function of stable symbols and config. It is computed once in `streamMlirUnits` from `registry.reverseMapping` and `StableNames`. Put it in `src/Compiler/IR/Mono/StableNames.elm`, next to the naming rules.

| Entity | Unit |
|---|---|
| Spec of `Global home name` with a project home | `home`, or `home#b` if the home's bucket count `k(home) > 1` |
| Spec with a package home (`elm/core`, `eco/system`, …) | `home#b`, where `b = H(symbol) mod k(home)` |
| `Accessor` spec (`accessor_<f>_$_H`), staging-wrapper and other synthetic homes (`eco/internal`, `eco/hoisted`, 02 §7) | pool `@synthetic#b` by hash |
| GO `_caf` spec; `_hoist_k`; lambdas; `_tail_`/`_lazy`; `$sret`/`$psplit`/`$hashed` workers and shims; the `eco.global` CAF slot | the unit of the owner or enclosing spec (from the symbol prefix, or `lambdaSymbols`' owner) |
| A lambda re-queued from another spec's codegen (BytesFusion `queueSkippedLambdas`, `Expr.elm` about 3536-3550; `Lambdas.elm:46-60` "generated once") | emitted in **every** unit that queues it, deduplicated at merge (same symbol ⇒ byte-equal op, else a hard error, as today's MONO_019 crash) |
| Type descriptor `eco.type_desc` | every unit that registers the type carries it, deduplicated at merge with an equality check (CGEN_109 design step 10's `linkonce_odr` idea, moved up to MLIR) |
| Kernel declaration | every unit that calls it (each fragment is self-contained), deduplicated at merge. Same ABI types, else an error, as `Context.insertKernelDecl:1129-1150`. |
| `main`, `__eco_register_ports`, flags, port and flag type registration (`Functions.registerRuntimeTypes :98`, `generateMainEntry :148`), effect managers (the union of the units' `ecoSystemManagers`) | **link unit**, regenerated every build |

**Bucket count.** It must be a pure function of the program, never of the cache's history, or clean ≠ incremental.
- `k(home) = 1` for project modules with at most `T` functions (T ≈ 500).
- Otherwise `k(home) = nextPow2(ceil(n/T))`.
- It changes only when a module crosses a power of two. When that happens, that one module's units reshuffle.
- Rejected:
  - "first requester": it depends on order;
  - "least-symbol requester": it flips like blockers E7;
  - an append-only pool: it is stateful.

**Why home + buckets rather than requester ownership.**
- Requester placement needs spec duplication in mono: X2 measured +19.5 % code, and X7 found soundness conditions.
- It is a stage-D decision. Grouping does not change code, so it can switch later without any naming change.
- Home + buckets gets X1's (iii) behaviour (`Prelude.head` edit: 1 unit) while avoiding (iii)'s failure: a new `Dict` instance dirties one `Dict#b` bucket, not the whole `Dict` unit.

---

## 4. Question 3: on-disk layout, assembly and garbage collection

### 4.1 Directory structure

```
eco-stuff/<ver>[/<builddir>]/                       (Builder/Stuff.elm:92-176; next to .eci/.ecot/d.dat)
  mlir-cache/
    FORMAT                                          "eco-mlir-cache 1"   (format version; mismatch ⇒ ignore all)
    <stampHex>/                                     one dir per stamp (§4.4); old stamps deleted wholesale
      key/<k0k1>/<unitKeyHex>.ecuk                  unit key record (small; the commit point)
      frag/<f0f1>/<fragHashHex>.mlirbc              fragment: a self-contained eco bytecode module (immutable)
      man/<entryHashHex>.ecum                       last manifests for an entry point (ring of N=3)
      tmp/                                          writeBytesAtomic temp files
```

**`unitKey`** = `H(stamp, unitId, [ (symbol, specSliceHash) sorted by symbol ], linkFlags)`.

**`.ecuk` record.** It uses the `.ecot`-style raw codec (`Utils.Bytes.Encode`/`Decode`, as in `Compiler/IR/Typed/ModuleArtifact.elm:60-71`), with:
- magic `ECUK`, format version, payload length and a payload checksum (11 §6: a corrupt cache file must never reach a decoder that can segfault);
- `fragHash` and `fragBytes`;
- the defined symbols (sorted);
- the referenced external symbols (sorted; for the back end's resolve step and the R4 dump);
- the type keys registered;
- the kernel declarations (symbol, ABI types, gcLeaf);
- the `ecoSystemManagers` used;
- the per-spec slice hashes (for the slices dump and diagnostics).

The link unit's generation needs the union of `ecoSystemManagers`, so the managers and kernel declarations are kept in the key record. **A hit never needs the fragment's contents**, only the key record (11 §4.1: the hash chain).

**`.ecum` manifest.** Magic, the entry point (`Terminal.Main`, ports and flags), the stamp, the sorted list of `(unitId, unitKey, fragHash)`, the link unit's `fragHash`, and the bundle hash.

### 4.2 Text vs bytecode fragments

**Bytecode** (the default output path; Make chooses text only with `--text-mlir`, `Terminal/Make.elm`).
- The writer's tables are module-global and numbered by first use (`StringTable.elm:11-14, 58-59`; `AttrType.elm:485, 518`). Op bytes therefore cannot be cut out of one module and spliced into another (blockers B1).
- Each top-level op is, however, encoded with no values in scope (`StreamEncode.elm:158-160`), so **a fresh `emptyStreamTables` per unit plus `assembleModule` per unit gives a valid stand-alone module** with no further work. That is doc 11 §2 L3's "self-contained per unit with fresh `StreamTables`".
- `func.func` is already encoded as an isolated region (`StreamEncode.elm:105-147`; `IrSection.elm:397-399, 542-575`). There is no lazy-loading metadata, and none is needed.

**Text.** About 6× the size, and the back end parses it far more slowly (unmeasured; 01 §3 gives a bytecode parse of 1.4 s). Keep text for `--text-mlir` debugging only, uncached.

### 4.3 Assembly: an eco bundle plus a shared loader

**The format.** A single output file (keeping `--output=<file>`) in a trivial container:

```
"ECOB" u32 version u32 nUnits
repeat nUnits:  u32 idLen, id bytes, u64 offset, u64 length, 16-byte fragHash     (sorted by unitId; link unit last)
then the fragments' bytes, back to back
```

**Front-end cost.** Reading the cached fragments and writing them out once is about 18 MB of I/O, roughly tens of ms. The in-process native path (`EcoNativeDriver`) can also take the manifest and fragment paths directly.

**The back end** (all five tools take exactly one module today):
- `ecoc.cpp:155, 263, 594-601`
- `eco-boot.cpp:39, 420, 730-739`
- `EcoNativeDriver.cpp:435, 453, 1508-1523`
- `jit/EcoProgramLoader.cpp:146-171`
- `jvm/EcoJvmDriver.cpp:188`

There is no MLIR-level merge anywhere (no `mergeModules`/`linkModules`). Add one helper, `eco::loadProgram(path, MLIRContext&) → OwningOpRef<ModuleOp>`:
1. Sniff the magic. Plain `.mlir` or bytecode goes through today's path, unchanged.
2. For a bundle, parse each fragment (in parallel; `MLIRContext` uniquing is thread-safe).
3. Splice the top-level ops into one module, in bundle order.
4. On a duplicate symbol: allowed only for `eco.type_desc`, kernel `func.func` declarations and `func.func` definitions whose op is structurally equal (`OperationEquivalence`). Keep the first; otherwise emit an error.
5. Verify.

Everything after that is unchanged: `EcoDensifyTypeIds`, the closed-world passes, `EcoSplit`, the JIT unit plan, and `eco-jvmc`'s table rebuild.

**Later, the per-unit back end** (doc 10 stage 1) takes the fragments themselves as stage-1 units, keyed by `fragHash` + stamp. The bundle index already carries the hashes.

**The alternative that needs no back-end change** (option (d)): keep one bytecode module and re-encode everything every build from cached op trees. That needs an `MlirOp` codec, re-encodes all 17.9 MB each build, and gives the back end nothing. Not recommended.

### 4.4 The stamp (every key includes it)

- the front-end compiler build id: a value embedded at build time, **not** the exe path or mtime (memory: the exe-location fingerprint trap);
- `Config.hash` (`src/Compiler/Config.elm:1559-…`): this already carries `nst`/`ntd` and the other artifact-affecting tokens (`lss=`, `cse=`, `span=`, `bfd=`, `playout=`, `ctorc=`, …);
- dev vs optimized mode (already separate builddirs), `--debug` policy, output kind, the cache format version;
- the `KernelFacts` table: a function of the compiler build, so the build id covers it.

### 4.5 Write protocol, concurrency and garbage collection

- **Write order** (11 §4.2): fragment (`frag/`, content-addressed, so a concurrent identical write is harmless), then key record (the commit point). Both go through `Utils.writeBytesAtomic` (`src/Utils/Main.elm:1624`: temp file + sync + move).
  - Off the critical path via `Builder/BackgroundWriter.elm:94`.
  - Today's `.mlir` write (`Backend.elm:504`, `IO.writeBytes`) is not atomic. The bundle write should be.
- **Concurrency:** lock-free (Eco's lock kernels are no-ops, 11 §6), so concurrent builds never corrupt anything.
  - **Caution for this container:** never let two experiment agents share a builddir. The memory notes say concurrent compiles corrupt the shared cache. Content addressing protects only the new store.
- **Read verification:** check magic, version, length and checksum. On a mismatch, treat it as a miss, delete it, and count it in `--stats`. If a fragment's bytes hash differently from `fragHash`, also a miss.
- **GC:** after a successful build, write the manifest (a ring of the last N = 3 per entry point). Then mark and sweep `key/` and `frag/` entries not referenced by any manifest in the stamp dir, with an age grace period (do not sweep files younger than the build start, which protects concurrent builds). Size cap with LRU by atime (11 §6). Stamp directories other than the current one are deleted when more than M exist.
- `--no-cache` (`CacheMode OneShot`, `Builder/Build.elm:177`) disables reads and writes.

---

## 5. Question 4: byte-reproducibility (clean build == incremental build)

**The requirement.** `fragment(U)` is a pure function of `slice(U)`, and the bundle is a pure function of the set of fragments plus the link unit. Everything positional today has to go:

| # | Positional or stateful today | Where | Fix |
|---|---|---|---|
| P1 | Node emission order = SpecId (discovery) order | `Backend.elm:310, 398` (`Array.toIndexedList nodes`) | Group by `unitOf`, sort units by id, and within a unit sort by `symbolOf` (`design.md` S7, blockers C4) |
| P2 | Lifted lambdas and tail functions are emitted in the trailer, round by round in queue order, after *all* nodes | `Backend.elm:250-252`; `Lambdas.elm:55-133`; `pendingFuncOps` | Run `processLambdas` per unit after the unit's nodes. Emit them sorted by symbol (or right after the owner, in the unit's symbol order). |
| P3 | Accumulators carried across all nodes: `kernelDecls`, `typeRegistry` (types registered so far), `ecoSystemManagers`, `pendingLambdas`, `nextOpId`, `nextVar` | `Context.elm:312-346` | **Reset per unit** (fresh accumulators from the `buildContext` base). Otherwise unit U's descriptors and declarations would include whatever earlier units registered, which depends on which units were regenerated. |
| P4 | A lambda's SSA base continues the previous function's `nextVar` | `Lambdas.elm:245-247` (blockers A1) | Drop `ctx.nextVar` from the max (1 line). It affects text only, but it must be fixed for P3's purity. |
| P5 | One `eco.type_table` with dense ranks, built from the whole registry in the trailer | `TypeTable.generateTypeTable` (`TypeTable.elm:267`) | Require `names.typeDescs` (one `eco.type_desc` per type, by key) for the cached path. Descriptors are emitted per unit in key order and deduplicated at merge. With the table, every build would need every unit's `MonoType`s, and there is no codec for them (D6). |
| P6 | Kernel declarations | `Backend.elm:261-270`: a `Dict` fold, so sorted | Already sorted. Emitted per unit. |
| P7 | Ports in discovery order; effect managers in `Set` order | `Functions.elm:243-378`; `Solver/Translate.elm:1221-1228` (blockers A3) | Sort ports by name. The managers come from the union of units' sets (sorted). This all lives in the link unit. |
| P8 | `main`'s `eco.flags_type`, the port registration operands | `Functions.elm:197-204, 370-381` | Symbol-valued under typeDescs. Link unit. |
| P9 | CAF `eco.global` emitted next to its thunk | `Functions.elm:821-839` | Fine: it stays in the owner's unit, sorted by symbol. |
| P10 | The whole-program sret fixpoint is capped at 31/7 passes in SpecId order; psplit is capped at 5 | `Backend.elm` sret/psplit (blockers E5/E6) | Not a reproducibility hazard: it is computed every build from the same graph. It is a *locality* hazard (the global fallback flips every sret member). Fix E5 with an uncapped worklist greatest fixpoint (10 §4.3). |
| P11 | Order-dependent GlobalOpt elections: E1 (`_fast_evaluator` representative = first SpecId), E3 (kernel forwarder = min SpecId), E7 (hoist owner), E9, E10 | blockers §2 | Not a reproducibility hazard (same input, same output), but SpecId shifts dirty far-away units. Least-symbol elections (about 10 lines each), or content-named hoists (E7). |
| P12 | Hash-bucket count and unit ids | new | A pure function of the program (§3.2) |
| P13 | Duplicate-symbol resolution at merge | new loader | Order-free: duplicates must be equal; keep the first in bundle order |
| P14 | Bundle header | new | Units sorted by id, link unit last, no timestamps or paths |
| — | Already clean | | No locations (`Loc.unknown`); no module attributes (`Backend.elm:501`); stable names (NAME_001); descriptor keys; `_tail_`/`_lazy` ordinals per enclosing function; no `Kv.foldUnordered` result reaches the output except through a keyed write (`Backend.elm:126-151`) |

**Caveats on hosts and modes:**
- The JS-hosted stages (Stage 1-5) can run with the cache **off**. Cache keys need not match across hosts. The *output* must still match across hosts, which it already does through the portable `StableHash` names.
- `names.stable` off (`nst=0`) ⇒ cache disabled: symbols there are counter-based.

---

## 6. Question 5: correctness gates

| Gate | Procedure | Passes when |
|---|---|---|
| G1 **warm == cold** (G6 extended) | For each edit of the X1/X12 (e1-e10) and X13 (e1-e11) corpora: (i) build the baseline with a warm cache, then apply the edit and build into the same cache (incremental); (ii) build with `--no-cache` or an empty cache dir (clean). Also chains of edits (fuzzed replays, 11 §8). | Bundles are byte-identical. Then `eco-boot-native` executables are byte-identical too: lowering is deterministic (X11). |
| G2 **verify mode** (validate twin, 10 §2) | `--mlir-cache=verify` regenerates every unit, including hits, and compares the bytes against the cached fragment. Run on the self-compile and the E2E suite after each edit of G1. | 0 mismatches. A mismatch prints the unit, the spec symbols and the first differing op: a missing slice component (§2.3). |
| G3 **shuffle** | An env knob in a test build permutes the node array or SpecId assignment, and the lambda queue order. | The bundle is identical (the P1-P4 purity check, independent of the cache) |
| G4 **R4 locality / slices dump** | `names.dump` (`design.md` §1.4) plus a new `slices.dump=<file>` with rows `unit \t symbol \t specSliceHash \t unitKey \t hit\|miss`. Diff two builds. | Units regenerated per edit ≤ the X13 "stable" column (0-14) plus documented E-fact churn. Every regenerated unit is explained by a changed own fingerprint or a changed slice component, reported per component. |
| G5 **cache poisoning** | Truncate, garble or swap random `frag/` and `key/` files. | Detected as a miss, and G1's bytes still hold (11 §8) |
| G6 **bootstrap** | Stage 8c's native fixed point (`compiler/CMakeLists.txt` about 753-790) compares bundles. Add one incremental fixed-point step: rebuild B with a warm cache and require the same bundle. | Equal |
| G7 **loader equivalence** | `ecoc --emit=mlir` of the bundle == of a single-file build of the same program (text) | Equal text |

**Cost gate (step C3).** Fingerprint plus slice time is at most 15 % of node codegen. The no-change build's MLIR phase falls to `buildContext` + slicing + bundle write.

---

## 7. Question 6: risks and open decisions (with recommendations)

| # | Decision or risk | Options | Recommendation |
|---|---|---|---|
| D1 | Output format the back end consumes | (i) bundle file + shared C++ splice loader; (ii) directory manifest; (iii) keep one bytecode module (needs an `MlirOp` codec, re-encodes everything) | **(i).** One file keeps the CLI and E2E semantics. The loader is about 150 lines, shared by 5 tools. It also prepares doc 10 stage 1. |
| D2 | Unit placement | home + hash buckets; requester ownership (needs mono duplication, X2/X7); JIT units | **Home + buckets** now. Revisit with stage D. |
| D3 | Slice exactness | static over-approximation + verify mode; a recorded read set (threading the context through about 180 lookups) | **Static + verify.** Add read-set recording only if verify keeps finding gaps. |
| D4 | Fingerprint hash | new 128-bit kernel (xxh3/BLAKE3) over a one-way `MonoNode → Bytes` encoder; pure-Elm `StableHash` | **Kernel.** Never `FNV.hash` or `Hash.hashed`: both are bounded, so collisions are certain on big nodes. |
| D5 | Will fingerprinting eat the saving? | — | Measure first (C0 + C3). Stop if fingerprint + slice > 15 % of node codegen. |
| D6 | Type info in cached builds | make `names.typeDescs` the default; or a MonoType codec to rebuild the positional table each build | **Make typeDescs the default** before caching. Measured cost: +5.2 % MLIR, +3 % executable, +6 ms start-up, no runtime cost (RESULTS A1-A4). Measure descriptor duplication across units in C2. If it is large, use a `@types#b` pool with a MonoType codec. |
| D7 | Class B counters cause spurious misses | reset per node; alpha-rename pass; ignore | **Reset per node** (`mono_inline_N`, `mono_cse_N`, `$ka`, `_kv`, `_eta`, `_pi`, `_h62ar<specId>`). Measure the miss rate with G4 first. |
| D8 | E-fact churn (E1, E3, E5, E7, E9, E10) degrades locality | fix now; accept | Fix **E5** (the global flip) and **E1/E3** (least symbol) before C4. Measure the rest with G4. |
| D9 | Cutoff granularity inside a unit | regenerate the whole dirty unit; per-spec op cache | **Whole unit** (about 27 ms median). Per-spec reuse needs an op codec. Not worth it. |
| D10 | Bucket size `T` | 250 / 500 / 1000 functions | **500.** Revisit with the back-end per-unit cost of X4 (lowering, not codegen, dominates unit sizing). |
| D11 | Cache default | opt-in `codegen.cache` config (token `mcc=1`) or always on | Opt-in until G1-G7 have been green for a release. Then on for dev and optimized builds; off for `--no-cache`, `--text-mlir` and the JS host. |
| D12 | Does the cache change generated code? | — | It must not. Fragment bytes = clean bytes. The only code change is the canonical emission order (P1/P2), which changes the back end's partitioning (B2/H2/C1/D5 consumers) but not semantics. Expect one bootstrap re-baseline. |
| R1 | Back-end positional blockers H1 (`__eco_str_N`) and H2 (2,000-global data slices) | — | Out of scope for the front-end cache, but they decide whether front-end locality reaches the objects. Fix them alongside (blockers H1/H2, about 30-40 lines each). |
| R2 | Stale-cache poisoning across compiler rebuilds where `V.compiler` does not change | — | The stamp uses an embedded build id. Delete stamp dirs wholesale. |
| R3 | Concurrent builds sharing a builddir in this container | — | Content addressing plus atomic rename. Keep the house rule: one compile per builddir. |

---

## 8. Step sequence (each step independently testable)

| Step | Content | Measured or checked by |
|---|---|---|
| **C0** | Sub-timers in the MLIR phase: `buildContext` (sret, psplit, ConstThunks, lambdaSymbols, ListTemplate separately), node generation, `processLambdas`, trailer, `collectAndEncodeOps`, `assembleModule`, write. One `--stats` line each. | Cold self-compile `--stats` (interleaved, unloaded machine). It tells how much of the 9.3 s is cacheable. Go/no-go for everything below. |
| **C1** | **Canonical order:** emit grouped by `unitOf`, sorted by symbol (P1). Lambdas and tail functions per unit (P2). Reset per-unit accumulators (P3). Fix A1 (P4). Sort ports (P7). Still one module and one table set. Make `names.typeDescs` the default (D6). | G3 shuffle test; bootstrap fixed point (re-baselined once); E2E `full`, `full-jvm`. `.mlir` size unchanged within noise. |
| **C2** | **Per-unit fragments and the bundle:** fresh `StreamTables` per unit, `assembleModule` per unit, the bundle writer, the link unit. C++ `eco::loadProgram` in all five tools, with merge deduplication. | G7 (`ecoc --emit=mlir` equality against C1's single file); bootstrap; E2E. Measure: bundle bytes against single-file bytes (table overhead), descriptor and declaration duplication factor, back-end parse time. |
| **C3** | **Fingerprints and slices, no reuse:** the kernel hash, the `MonoNode → Bytes` fingerprint encoder, the static slice per spec, unit keys, and `slices.dump`. Reset the class B counters (D7). | Cost against node codegen (≤ 15 %). The G4 dump over the edit corpus: predicted regenerated units per edit, and the per-component reasons. Compare with X13 (0-14 of 312). |
| **C4** | **Reuse:** cache store (`key/`, `frag/`, atomic writes, checksums), lookup, skip generation on a hit, `--mlir-cache=verify`. Fix E5 and E1/E3 (D8). | G1 (warm == cold, bundle and executable), G2 (verify: 0 mismatches on the self-compile and E2E), G5 (poisoning). Warm one-edit MLIR-phase time against C0. |
| **C5** | Manifests, GC, size cap, stamp cleanup, `--stats` cache counters (hits, misses, corrupt). | A GC test: sweep after N builds keeps the current units; concurrent build safety (two builds into one cache dir: both outputs correct). |
| **C6** | Bootstrap incremental fixed point (G6) and a fuzzed edit replay in a nightly-style local gate. Not CI: the memory notes say heavy checks are local only. | G6; fuzz replays |
| **C7** (back end, separate) | Feed fragments as doc 10 stage-1 units (keyed by `fragHash` + stamp), the H1/H2 fixes, then TL3 and stage 2 (11 stages A/B). | X11-style object reuse per edit |
| **D** (later) | The per-owner mono driver with a Mono codec or a server, to attack the 24.5 s | 04, X7, 10 §3 |

---

## 7. Skipping the global phase

Follow-up question: can a unit's cached MLIR be validated before monomorphization (or while cheaply re-walking it), so that mono, GlobalOpt and codegen are all skipped for unchanged code?

Status: read-only, 2026-12-21. "M" marks a measured figure, "E" an estimate, and "P" something that needs a prototype to know.

### 7.1 What the 24.5 s monomorphization phase contains

**The stats cannot break the 24.5 s down.** `--stats` has one timer, `PhaseMono` (`Builder/Generate.elm:1006-1045`), around `Steps.monomorphize` plus four checks: stage arity, Dynamic, port types and layout.
- Three steps run before it under no timer at all: the id assignment (`Steps.prepareRoot`, `Generate.elm:894`), preMono (`:915-919`) and the typed-graph load.
- In `t3/descs-r1` the named phases sum to 57.8 s against a 61.6 s wall clock. So those three take about **3.8 s (M)**, which agrees with X6 (assign 3.0 s, preMono 0.3 s, load 0.6 s warm).
- No sub-timer inside mono exists in the code or in `/tmp/stable-ids/timing`.
- The best profile available (`benchmarks/lss-compile-opt-loop.md` §"Where the time is now", perf of a self-compile) is by cluster, not by step: GC about 30 %, the memcpy inside GC about 11 %, `resolve` 6 %, string compare 7.6 %, `Dict` 6.9 %, generic dispatch 4.3 %. The cost is spread across the whole engine.

The structure of the phase, read from the code (`Monomorphize/Solver/Monomorphize.elm:121-213`):

| Step | Code | Nature | Share of 24.5 s |
|---|---|---|---|
| `initState`: global-id seeding, `FreeLocals.lambdaTable`, kernel alias arities | `:3537-3600`, `seedGlobalIds :3617` | one linear walk of the TOpt graph | small (E) |
| **drain**: per work item, `processItem` | `:3720-3780`, `:3809-4005` | **per spec, proportional to the specialized body** | **most of it (E: ≥ 85 %)** |
| ↳ `Engine.resetItem`, a fresh union-find store per item | `Engine.elm` (`freshStore`, `resetItem`) | per item | |
| ↳ `specializeNodeSaturating`, then `Translate.translate`. Constraint loading, unification against the demanded type, zonk read-back and MonoNode construction are **interleaved, not separate stages**. There is no "constraint generation" step that could be timed apart from solving. | `:4055-4140`; `Translate.elm:484, 659, 1571, 1637` (7,725 lines) | per spec | |
| ↳ LSS inside the item: `LssInfer.signatureFor` (per definition or `Cycle`, memoized run-wide, computed bottom-up from **typed bodies**, never specs); member interning; sets on arrows in the store | `LssInfer.elm` (module docs, 1-110); `Engine.internMemberKey`, `lambdaInstanceMemberId :855` | per definition (signatures) and per item (sets) | P |
| ↳ `enqueueSpec`: get-or-create callee specs. Under LSS a demand on an existing key **joins** into its stored type and marks it dirty (LSS_010 flush rounds) | `Engine.elm:3001-3060`; flush at `Monomorphize.elm:3723-3760` | effect on other specs | dormant on the self-compile (`rounds=0`, IB/02 §3) |
| ↳ `harvestSuperTableExcept`: this item's `number` facts go into the run-wide super table, which later items read during zonk | `Engine.elm:3499`; read at `Store.elm:2582` | **order-dependent and global** | |
| ↳ completion join, `ResolveAccessorValues.rewriteNode`, `finishNode` | `:3920-4005`, `:4353` | per item | |
| **Four settle passes** (rewrite registry *types* only, never nodes; 10 §3.1) | `:180-184`; `settleVarCtorRows :436`, `settleCtorRows :336`, `settleVarSuccessors :1142`, `settleVarLambda :687` | **global** (a union over every construction and use) | E: under 1 s (linear sweeps plus `varSuccPass` rounds) |
| `mergeConvergedSpecs` (one sweep plus a node remap) | `:230-330` | global and cheap | E: tenths of a second |
| `assembleRawGraph`, `buildMemberOrigins` | `:4479-4640` | global and linear | small |
| `MemberNames.nameSpecs` (stable names: member renderings and spec hashing, before prune) | `:194-195`; `Solver/MemberNames.elm` | global, linear in specs and members | M: the names-on vs off cost is about 0.6-0.8 s of mono (RESULTS A1: off 23.6 s vs keys 24.4 s) |
| `pruneGraph` (reachability from main, closing number variables) | `:4671-4730`; `Monomorphize/Prune.elm` | global and linear | small |

**Reading.** Almost all of the 24.5 s is the per-item drain, and it scales with the code being specialized. The inherently global parts are:
- the settles, merge, naming and prune after the drain. They are linear sweeps over *results*, not solving.
- two cross-item channels inside the drain: the super table (number taint) and LSS shared-key joins.
- run-wide id supplies: SpecIds, member ids, lambda uids and `globalIds`. These are numbering, not solving.

**P: the first prototype step.** Add sub-timers for drain, settles, merge, assemble, naming and prune. Inside the drain, add per-item time histograms (by spec). That number decides how much replay (§7.3) can save.

### 7.2 The true inputs of one spec's final MLIR

Direction of flow:
- **↓ DOWN**: from callers or requesters (demand, which specs exist).
- **↑ UP**: from callees (summaries or bodies).
- **⇅ ALL**: depends on every user program-wide (reverse or global).
- **≡ LOCAL**: the spec itself.

| Class | Fact | Where it is decided | Flow |
|---|---|---|---|
| (a) source | The global's TOpt node after PreMono: AliasForward, EtaExpand, TypedDebugValues/KernelValues, and **PreMono InlineSimplify, which inlines callee bodies across modules** | `Steps.preMono :198-253` | ≡, plus ↑ for the inlined callee bodies |
| (a) | Post-mono InlineSimplify copies of callee *spec* bodies (threshold 10, at most 4 rounds) | `MonoOpt/InlineSimplify.elm`; `Steps.inline :723` | ↑ |
| (a) | BytesFusion reification of encoder/decoder bodies at codegen | `Ctx.inlineBodies` | ↑ |
| (a) | Annotations of the global and of its callees (`annotationOf`), node shapes of callees (`nodeOf`, alias, arity, kernel licence) | `Engine.elm:2469-2530` | ↑ |
| (b) key | Global + MonoType, with lambda sets on every arrow | the demand at the caller's `enqueueSpec` | **↓**. Under LSS_010 the stored type is the **join of all demands** on the key (⇅, dormant by default). Post-drain **settles** rewrite stored rows from all construction sites (⇅, registry only). `mergeConvergedSpecs` unifies equal final keys (⇅, cheap). |
| (b) | The lambda sets' contents | callee `LssSignature`s (↑, a per-definition summary from typed bodies), the caller's arguments (↓), joins and settles (⇅) | ↑↓⇅ |
| (c) | Callee symbols | the caller's own demand plus the callee key hash (NAME_001) | ≡ (caller-decided) |
| (c) | Number taint (CNumber vs CEcoValue residuals, number-multi eligibility, kernel licences) | `superTable`, harvested from earlier items in drain order, read in zonk (`Store.elm:2577-2582`) | **⇅, order-dependent** (10 §3.5) |
| (c) | μ-tie: the smallest member id; `demandQualified` | `Monomorphize.elm:4009`; blockers E11 | ⇅, order-dependent |
| (c) | Representation of every type touched: EraseWrappers, NullableMaybe, TaggedUnions, KernelVisible, RepresentationMeets | `Steps.representation :393` | **⇅ per type** (meets over all uses) |
| (c) | Inline decisions | callee size and SCC (↑), caller budget (≡). The arity-raise census is ⇅ but off. | ↑ |
| (c) | Prune, KnownCtorCase | reachability from main | ↓ |
| (c) | Staging slot classes | `Staging.regroup` | ⇅ (pooled; every class is unanimous in practice) |
| (c) | AbiCloning: member blocked, group representative (`_fast_evaluator`), unanimity, devirt uniqueness, kernel forwarder, `_closure_kind` | `MonoOpt/AbiCloning.elm` (blockers E1-E4) | **⇅ per member** |
| (c) | CallInfo, MemberArity | callee staging (↑); member arity over all instances (⇅) | ↑⇅ |
| (c) | CafHoist (owner = least-symbol referrer, sharing, budget 8192) | `MonoOpt/CafHoist.elm` (E7, E8) | ⇅ |
| (c) | sret membership (greatest fixpoint, plus the "a let site exists anywhere" gate), psplit (Jacobi, both ways), `$hashed`, const thunks, null-cons, ListTemplate licence | `GenerateMlir/Backend.elm:101-181` | sret ↑ plus ⇅ gate; psplit ⇅; const-thunk ↑; ListTemplate ⇅ |
| (c) | Type descriptors (content = representation) | `TypeTable.generateTypeDescs` | ⇅ per type |
| (c) | Kernel decl gc-leaf | `KernelFacts` (a function of the symbol) | ≡ |
| (c) back end | gc-leaf, cap budget (↑), coverage and addr-taken (⇅), reach (↓), solo-callee inline (⇅ count) | C++ (doc 10 TL3) | outside the front-end fragment |
| (d) | Config, compiler build, kernel tables | stamp | global constant |

**What this means for the owner's intent.** The final MLIR of an unchanged function legitimately depends on **⇅ facts that new code elsewhere can flip**: a type's representation, an AbiCloning group's representative or unanimity, sret/psplit gates, settled rows, CafHoist sharing, and number taint. So no design can validate a fragment *from the unit alone* before the global phase. It always needs either:
- a re-run of those global solves, which are cheap if they run on *summaries* (10 §6: milliseconds) and cost 3.5 s today on full nodes; or
- a contract that makes them unit-local (02 §4, 09 §4.1).

The heavy part, per-spec translation, is however almost entirely ↓/↑/≡ plus two ⇅ channels (taint, joins). That is what makes skipping it feasible.

### 7.3 Designs for early validation

**(i) Verifying traces (Shake/Salsa).**

For each spec translation, record its *read set* and its *effect log*.
- The read set: the template hash; the stable key; the callee annotations, node shapes and `LssSignature`s it consulted; the super-table entries it read; member keys looked up; `demandQualified`; config.
- The effect log: demands enqueued (as stable keys), joins, members minted (as stable keys), the super-table harvest, and the lambda-uid and kernel-arg counter increments.

What can be re-derived without running the specialization:

| Fact | Re-derivable cheaply? |
|---|---|
| template hash (post-PreMono TOpt node) | **yes**: one walk of the TOpt graph. MVarIds and SrcLambdaIds must be **normalised per definition**, because `AssignMVarIds` numbers them over the merged graph (X6 §4; the super table is keyed by MVarId, `Store.elm:2582`). |
| annotations, node shapes | yes (TOpt / `.eci`) |
| `LssSignature` of a callee | **yes**: it is a per-definition summary of typed bodies (`LssInfer.elm` docs). Cacheable like `.eci`, keyed by body hash plus the referenced signatures, with early cutoff. |
| the spec key itself | **only from the caller's recorded demand.** So the root of the walk is `main` (plus the flags init), whose key comes from its annotation (`Monomorphize.elm:150-162`). Every other key comes from replaying a parent's effect log. |
| super-table entries read | yes, if every earlier item's harvest is replayed in the same order (the harvests are in the effect logs) |
| member ids, SpecIds, lambda uids | yes, by replaying mints in drain order. Cached nodes must hold **stable keys**, not ids (MemberNames' `M(m)` renderer exists; NAME_001). |

The verification walk *is* a replay of the drain. Pop an item, compute its read-set hash, and on a hit apply its effect log (enqueue the recorded demands and re-intern the recorded types and members) and install the cached node. Nothing is solved. Its cost is the replay of every item's effects: type interning (hash-consing was about 20 % of mono before the LSS loop's step 2), registry get-or-create, and member interning. **E: 10-25 % of today's drain, so 2-5 s. P.**
- Joins: replaying the recorded demands reproduces them, and a new demand that joins into a cached spec changes its stored type, so the next check misses. Correct.
- Clean == incremental holds **by construction**, because a replay reproduces exactly the state a full translation would produce, as long as the read set is complete. That is checked by a verify mode (re-translate hits and compare) as in §6 G2.

**(ii) Module summaries plus a global re-solve (the thin link).**
- **Feasible for the post-mono phases**: representation meets, AbiCloning, sret/psplit and settles. Doc 10 TL1/TL2 already specifies the summaries and solves (milliseconds), and X7c showed owner-spanning settles can stay ⊤ at zero cost.
- **Not feasible for monomorphization itself without rewriting it.** Demand discovery happens *by translating*: a body's callee demands are the unifier's result for that body at the demanded type, including let-polymorphic local instances, number-multi, kernel licences, μ-ties and alias forwarding (all inside `Translate.elm`, 7.7k lines).
  - A summary "instance requests as a function of my type arguments and lambda sets" amounts to an abstract interpretation of each body over type and set variables. That is a new monomorphizer.
  - The LSS part *is* already summary-shaped at definition level (`LssInfer`, SCC-granular, no specialization), but the per-spec set contents also need the caller's arguments and the item's own flows.
  - "Pure solve vs Translate" cannot be measured because the two are interleaved. There is no separable solve to time.
  - **Verdict:** use summaries for LSS signatures and for post-mono facts, not for demand discovery.

**(iii) Per-definition memoization inside the existing driver.**
- This is (i) seen from the inside. Keep `drain` and memoize `processItem(specId)` on (template hash, stable key, consumed-facts hash).
- The engine is unusually well suited:
  - every item already gets a **fresh store** (`Engine.resetItem`);
  - run-global state is explicit in `S` (`Monomorphize.elm:3540-3600`);
  - **nodes are final when the item ends.** Settles touch registry types only (10 §3.1). Merge only remaps SpecIds (`:255-290`). A dirty retranslation is a new item with a new stored type, so a memo miss.
- So lambda sets are **not** "only known after a global fixpoint" for node bodies. The fixpoint parts (settles, joins) feed registry rows and AbiCloning's `matchSpec`, which run after mono and are recomputed every build anyway.
- **What must be stored:**
  - per spec: the MonoNode with stable references (spec keys and member keys, not ids), its effect log, and its read-set hash;
  - per definition: the `LssSignature` in stable-key form.
- **No Mono codec exists.** `.ecot` holds TOpt plus TypeEnv only (`Compiler/IR/Typed/ModuleArtifact.elm:60-71`), and `Monomorphize/Diff.elm:248-360` is a deliberately partial writer. A MonoNode/MonoType encoder and decoder is a new component, roughly the size of the TOpt codec (P).
- Live mono output is about 150-200 MB of heap (11 §2 L1). Elm decoding of all of it each build is **E: 2-5 s**.
- The server alternative (X8: viable, about 0.3 s release per build) keeps `S` and the nodes live with no codec. The runtime lacks IPC and file watching (05).

**(iv) Better: order-free incremental re-drain (what (iii) becomes once the order dependence is removed).**
- If every order-dependent channel becomes order-free, the drain's result is a function of the *set* of demands, not of their order. Under that condition, a rebuild need not replay unchanged items at all. The channels are:
  - number taint scoped to the requester's import closure (10 §3.5);
  - the μ-tie by stable member key (E11);
  - joins kept as per-demand contributions, so a removed demand can be retracted (04 §3);
  - settles re-run from rows (cheap).
- The rebuild keeps the previous build's registry and nodes (server, or the codec of (iii)), re-translates only items whose read set changed, propagates new and removed demands, and re-runs settles, merge and prune.
- Numbering then differs from a clean build, but **no id reaches the output** (NAME_001), so bundles are still byte-identical.
- The cost is proportional to the changed items and their demand ripple, not to the program. This is IB/04's "re-demand only what changed", and it removes (i)'s 2-5 s replay walk.

### 7.4 Recommended design and staged path

**Recommendation:** (iii) with (i)'s verifying traces first (replay keeps clean == incremental true by construction), then (iv), then (ii) for the post-mono phases. Three cache layers, each keyed by its own inputs:

| Layer | Cached | Key | Validated |
|---|---|---|---|
| L-sig | `LssSignature` per definition or `Cycle` (stable keys) | H(post-PreMono body, id-normalised; referenced signatures' hashes) | bottom-up, with early cutoff |
| L-mono | per spec: MonoNode (stable refs), effect log | H(stamp, template hash, stable spec key, read-set hashes: callee annotations and shapes, signatures, taint entries read, `demandQualified`) | by the replay walk from main |
| L-mlir | per unit fragment (§3-§4) | the §2.3 slice | late cutoff after the post-mono global passes |

Still every build:
- parse/check (0.05 s warm, M);
- load, assign, preMono (3.8 s, M);
- template hashing (E 0.3-0.8 s);
- signature check (E small);
- the replay walk (E 2-5 s, P);
- dirty translations (ms);
- settles, merge, naming, prune (E 1-2 s, P);
- MonoNode decode (E 2-5 s, or 0 with a server);
- representation 1.6, inline 0.64, GlobalOpt 1.3 (M);
- codegen-entry tables plus late cutoff (E 1-3 s).

**One-function body edit: E ≈ 14-23 s to the bundle** (12-18 s with a server), against about 41 s today.

Blast radius under this design (mono items re-translated / MLIR units regenerated):

| Edit | Mono | MLIR units |
|---|---|---|
| Body edit of a non-generic `f`, same signature | f's specs only. Its `LssSignature` re-derived; if unchanged, cut off. | f's unit, plus units whose specs **inline** f (↑) |
| New function plus a call | the caller's specs plus the new spec | 1-2 units (X1 e8: 1) |
| New instance of a generic | the requester plus the new spec subtree | the requester's unit plus one bucket of the generic's home (§3.2) |
| New lambda passed to a HOF | the requester, plus the HOF re-specialized at the new set (per-lambda keys). If the lambda is stored in data, the settled rows of that type change (registry only). | the requester, the new specs' buckets, and any unit whose AbiCloning `matchSpec` reads those rows (⇅, usually 0: X7c, X1) |
| New constructor on a type T | front end re-checks T's importers; every item whose read set touched T's union (case translation, ctor specs) | every unit touching T's layout (essential; X1 e4 about 9 %) |
| A type's representation flips (Nullable, Tagged, erased) | none (post-mono) | every unit with that layout in its slice, plus the descriptor |
| Number taint shift | items that read the changed entry | follows |

**Prerequisites that do not exist yet:**
1. Sub-timers inside mono (§7.1).
2. Per-definition id normalisation for template hashes and taint keys. Today MVarIds and SrcLambdaIds are numbered over the merged graph (`PreMono/AssignMVarIds`). `design.md` §2.1 already renders SrcLambdaIds as `holder#ordinal`; do the same for MVarIds by (definition, ordinal).
3. A stable-key MonoNode/MonoType codec, or a server.
4. Read-set and effect-log recording through the `S`-threaded accessors (`Engine.nodeOf`, `annotationOf`, `lssSignatureOf`, `enqueueSpec`, `internMemberKey`, `harvestSuperTableExcept`, zonk's taint read). This is possible because `S` is threaded everywhere, unlike codegen's pure `Ctx` reads.
5. Replay of effect logs, including joins and the counter increments.
6. A verify mode (re-translate every hit and compare).
7. For (iv): order-free taint, μ-tie and retractable joins.
8. For the late layer: everything in §8 C0-C5.

**Staged path** (each stage useful and testable on its own):

| Stage | Adds | Saves (E) | Test |
|---|---|---|---|
| S-C | late cutoff before codegen (§8 C0-C5) | up to about 7 s of the 9.3 s | G1-G7 (§6) |
| S-M0 | sub-timers in mono; per-item time census; template hashing with id normalisation (no reuse); a dump of how many items *would* hit per edit on the X1/X13 corpora | 0 (measurement) | predicted hits per edit; the hashing cost |
| S-M1 | L-sig cache (`LssSignature` per definition, bottom-up, early cutoff) | P (signature inference share unknown) | verify: re-infer and compare |
| S-M2 | L-mono with a codec, replay walk, verify mode | E 10-15 s of the drain | G1 warm == cold bundles over the edit corpus; verify 0 mismatches; replay cost against the drain |
| S-M2' | the same with a server instead of the codec (X8 heap release) | + the decode time | the same gates |
| S-M3 | (iv) order-free taint, μ-tie and retractable joins; incremental re-drain (no replay of unchanged items) | the remaining replay time (E 2-5 s) | G1 (output identical despite different numbering); a shuffle test (G3) on the drain order |
| S-M4 | thin link for the post-mono phases (10 TL1/TL2), so the post-mono passes run per unit; unchanged units' nodes are never decoded | E 3-8 s (representation, inline, GlobalOpt, decode) | validate twin per link (10 §2) |
| S-M5 | per-definition assign and preMono, cached with `.ecot` | about 3.8 s | bootstrap; G1 |

**End state (E):** a one-function edit costs parse/check + dirty items + the link solves + the dirty units' codegen, which is a few seconds (11 §7 stage D).

**Measured, estimated, unknown:**
- **Measured:**
  - phase totals (t3);
  - the untimed 3.8 s gap;
  - the names cost (about 0.7 s);
  - X6 warm timings;
  - X13, X1 and X11 dirty-unit counts;
  - X7c (settles at ⊤ cost nothing).
- **Estimated:**
  - the drain share (≥ 85 %);
  - replay at 10-25 % of the drain;
  - decode at 2-5 s;
  - settles, merge and prune under 2 s;
  - the 14-23 s edit time.
- **Needs a prototype:**
  - the per-step split of mono;
  - replay cost;
  - read-set completeness, i.e. whether any engine-global memo (`callMemo`, `schemeMono`, alias verdicts, `monoMemo`) is not semantically transparent;
  - effect-log and codec size;
  - whether LSS joins stay dormant on real edit sequences.
