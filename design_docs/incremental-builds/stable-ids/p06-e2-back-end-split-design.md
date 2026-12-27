# Part 06, step E2: the back end lowers only what changed (design)

Draft of 2026-12-24 for `/work/plans/incremental-front-end-06-back-end-chain.md`. Read-only work:
nothing was built, run or timed for it. Times come from that plan's "E1 as measured" (cited as E1)
and from the as-built section of `eco-run-tiering-12`.

Marks used: **[I]** inferred from reading, not verified by running. **[E]** an estimate.
Paths are relative to `/work/runtime/src/`; `Passes/` is `codegen/Passes/`.

---

## 0. Decisions needed from the user

**D1 and D2 were answered yes by the user on 2026-12-25.** Stage A is still built and measured before stage B. D3 and D4 follow the
recommendations below unless the user objects.

**This draft cannot be accepted, and no part 06 code may be written, until D1 is answered.** No agent's
message counts as the answer.

| # | Question | Recommendation |
|---|---|---|
| **D1** | M32 (1) says "parsing, verification and the whole-program MLIR pipeline stay up front". May `eco run` reuse the cached lowering of unchanged fragments, so that before `main` it parses, verifies and lowers only the changed ones? This is **stage A** below: the whole lowered program is still in memory before `main`, and every whole-program decision is still computed from its IR on every run. | **Yes.** |
| **D2** | May `eco run` also make the whole-program decisions from **cached summaries**, and parse an unchanged fragment only when a unit needs it, possibly while the program runs? This is **stage B**. It fully reverses M32 (1), and facts the code trusts without a check would come from a cache. | **Decide after stage A is measured.** By the model, B adds about 1.1 s to A's 6.5 s, and carries nearly all of the heap-corruption risk. |
| **D3** | If a cached fragment disappears or is damaged *after* `main` and re-lowering it from memory gives a different result, the run can only stop with exit code 125. Acceptable? (Stage B only.) | Yes. R-B38 already ends this way when its fallback fails. |
| **D4** | The fragment entries of the compiler take about 100 MB on disk **[E]**, beside a program set of about 115 MB. The unit cache's default cap is 1 GiB (`kDefaultMaxBytes`). Separate cap for fragments? | Yes: 512 MB of their own, least recently used first. |

**The main finding is that the step splits in two.** The plan treats "reuse lowered fragments" and
"decide from summaries" as one thing. They are separable, and the first gives most of the gain with
little of the risk.

| Path, after edit e1 | To `main` | Saving | New trust |
|---|---|---|---|
| Today | 10.9 s | | |
| **Stage A**: cached lowered fragments, all loaded; decisions from IR | 4.4 s (3.9 to 7.8) **[E]** | 6.5 s (3.1 to 7.0) | the key of a lowered fragment |
| **Stage B**: summaries, late parsing | 3.3 s (3.1 to 4.9), E1's model | 7.6 s (6.0 to 7.8) | that, plus every summary-decided fact |

The weak figure in A is the parallel load of about 100 MB of lowered bytecode (section 8.2). Step
A0 measures it before anything else is built.

---

## 1. Overview

```
bundle bytes (private memory)
  |  hash each fragment (8 ms)
  v
LOCAL FACTS  per fragment: passes 1-9 (phase 1)     key: bytes + engine key
  |  exchange, program-wide, no IR
  v
INTERFACE RECORD  per fragment
  v
LOWERED FRAGMENT  phase 2 applied, passes 10-18     key: bytes + record + engine key
  |
  +-- stage A: load all, splice into one module, link step, passes 19-21, compaction,
  |            then exactly today's plan, facts, engine
  +-- stage B: load summaries only; solve; parse a fragment when a unit misses
```

Three rules hold throughout.

1. **The whole-module path stays** as reference and fallback. It serves text MLIR and single-module
   input, `ECO_TYPE_DESCS=table` (ranks are program-wide), `--no-cache`, `--eager`, and any case the
   split declines. If the split fails before `main`, the run takes the whole-module path on the
   in-memory input, so the user sees today's messages.
2. **Unit modules must print identically on both paths.** No tolerated differences.
3. **`eco make` never uses the split** (section 9).

---

## 2. The interface record

### 2.1 What each pass reads from outside its fragment

| Pass | Reads | In the record |
|---|---|---|
| 3 PAPSimplify (`SaturatedPapToCallPattern`, `MultiUsePapElisionPattern`) | that the closure target resolves, and that it is not an `llvm.func` (`usesArgsArrayConvention`) | a `func.func` declaration with the eco type |
| 6 UndefinedFunction | that each direct callee of `eco.call` is a top-level `func.func` | the declaration; the real check moves to the link step |
| 8 ControlFlowToSCF | the equality kernel's declaration, under a non-default switch only | nothing: the fragment carries its own kernel declarations; the switch is in the engine key |
| 9 ListTemplate | `eco.list_chunks` on any function; phase 2 needs every use in the program | switch `listChunks`; per callee, `unwind = none or kind` |
| 11 SpanTemplate | nothing (helpers depend on the kind only) | nothing |
| 12 FoldProject (`cafBodyPure`) | the **body** of each called `eco.caf_memo` function | one bit `cafPure` per CAF |
| 13 MarkGCLeafCalls | `is_kernel` and `eco.gc_leaf` on the callee | nothing: only kernels carry them, every fragment declares the kernels it uses, and `gc_leaf` is a function of the symbol (CGEN_117) |
| 15 SpanToLLVM (`leafCallee`) | leaf stamps on runtime declarations | nothing, given P3 in 2.4 |
| 16 EcoToLLVM, bodies | `listChunks`; callee's `eco.caf_memo` and result type (`rewriteCafCallSitesFast`); eco type of every closure target (`origFuncTypes`, `deriveAllParamKinds`) | switch; type; `cafMemo` |
| 16 EcoToLLVM, products | whether a closure target is *defined*; all saturation signatures; least capture counts | not in the record: moved to the link step |
| 17 ListCursor | whether `__eco_list_tail_inline` is declared | nothing: it is declared only if the fragment uses it |
| compaction (`compactCalls`, `codegen/EcoSplit.cpp`) | whether the callee is only declared | not in the record: compaction stays after the link step (3.4) |

An earlier idea, compacting inside each fragment, is **wrong**: passes 20 and 21 read `llvm.call`,
and compaction turns kernel calls into the unregistered `eco.mcall`, which they would not see.
Also, `EcoSymbolGraph` counts a callee of `eco.mcall` as an address use, so wrongly compacting a call
to a program function would change solo callees, imports and the unit plan, not just text.

### 2.2 Encoding

```
"ECOIFR" version:u32
switches: listChunks:u8
count:u32, then per external symbol referenced by the fragment, in byte-wise name order:
  name, class:u8 (program function | kernel | runtime), ecoType (printed form),
  cafMemo:u8, cafPure:u8 (0 unless cafMemo), unwindKind:u8 (0 = none)
```

Strings are length-prefixed; integers are little-endian. The record hash is BLAKE3 of these bytes.
The same encoder feeds the key and materialises the declarations, so a field cannot be used but not
keyed: **the lowering receives the record only, never the program.**

A symbol nobody defines goes in as `class = unresolved`. The run then takes the whole-module path.
Missing entries therefore never fall silently into passes 3, 12 and 13.

### 2.3 Local facts, and why there is no cycle

Local facts are a pure function of the fragment's bytes and the engine key. They are collected by
running passes 1 to 9 (phase 1 only) with every external symbol declared from its uses.

| Fact | Used for |
|---|---|
| each defined symbol: eco type, `eco.caf_memo`, `eco.list_chunks`, hash of its input op | other fragments' records; duplicate check |
| `cafPure` for each CAF | records |
| phase 2: the local verdict on each function's body, and its kind | the unwind decision |
| each referenced program function: any use that forbids phase 2 (address taken, `musttail`, wrong result shape); any outer call | the unwind decision |
| external references | the record's name list |

`cafPure` is read at pass 12 but computed here. It asks for a body with no regions and only trivially
dead operations, which depends on the CAF's own fragment **[I]**: no interface fact turns an impure
operation into a pure one before pass 12. The twin (section 6) checks it at pass 12.

The exchange then fixes the phase 2 set (local verdict, and no forbidding use anywhere, and at least
one outer call) and builds each record. One pass, no iteration.

**Effect on reuse.** Changing a function's body re-lowers its fragment only. Changing its type, CAF
purity or unwind kind also re-lowers fragments that reference it. Adding a function re-lowers nothing
else. Adding the first `eco.list_chunks` re-lowers everything.

**Rejected:** a record holding all declarations of the program (every edit would re-lower
everything); front-end-supplied records (makes the back end trust the front end's keys).

### 2.4 Prerequisite changes to existing code

| # | Change | Why |
|---|---|---|
| P1 | `g_satSigs` and `g_minCaptured` (`Passes/EcoToLLVMClosures.cpp`, near line 1390) become state of one pass run | they are file statics cleared per run, so two fragments cannot lower at once |
| P2 | The span alias domain (`Passes/SpanToLLVM.cpp` line 3008) gets a fixed string id | today it is a distinct attribute per pass run. Per-fragment lowering would make one domain per fragment, and a unit from two fragments would print two. The MLIR attribute accepts any id. Scopes stay distinct. |
| P3 | The link step requires equal copies of every runtime declaration | `EcoRuntime::getOrCreateFunc`, `declareFunc` in SpanToLLVM and `ensureFn` in ListCursor all return an existing declaration **unchanged**, so attributes can depend on which pass came first. Of the literal names I compared, SpanToLLVM and EcoToLLVM share two (`__eco_alloc_inline`, `__eco_resolve_fwd`). Both passes mark both of them leaf, so these agree. Names held in constants were not compared, hence the check. |
| P4 | ListTemplate phase 2 (`tryRewriteUnwind`) splits into analyse, decide, apply | apply needs only (callee, kind) in the caller and nothing external in the callee |
| P5 | FoldProject takes purity from an attribute on declarations | the body is not there |

`emitSatBegin` (same file, near line 1815) also reads the program-wide signature set while lowering a
body, which E1 missed. The site's own signature is always in the set because the pre-pass records it
from the same types, so a fragment's own set gives the same answer **[I]**.

---

## 3. The two-stage split, pass by pass

### 3.1 Local stage, per fragment

Passes 1 to 9 (phase 1); exchange; phase 2 applied; passes 10 to 18. A fragment is verified on its own
once its declarations are in place, both after parsing and after pass 18.

The driver lowers fragments in parallel, one fragment per task. All share one `MLIRContext`, whose
attribute uniquing is safe across threads, with all dialects loaded first. Whether pass managers
nested in the context's own pool behave well is **not verified**; if not, fragments run one after the
other, which costs nothing for a small edit.

### 3.2 What the template passes do across fragments

- **ListTemplate phase 2**: decided in the exchange, applied locally. The callee's fragment rewrites
  the body. Each caller's fragment wraps its calls (`eco_scratch_mark`, `eco_scratch_finish_fwd`),
  needing only the kind.
- **SpanTemplate**: each fragment that needs `__eco_list_append_k<kind>` makes its own copy. The link
  step keeps one.

### 3.3 Program-owned IR

| Product | Made by | Rule |
|---|---|---|
| typed wrappers `__closure_wrapper_typed_*`, append helpers, evaluator layouts, string literals and slots | each fragment that needs them | named by target or content; the link step keeps the first in bundle order and **fails on an unequal copy** |
| CAF flags | the CAF's own fragment | single owner |
| evaluator descriptors `__eco_evaldesc_*` | each fragment that needs them, with the saturation field empty | first copy; the link step fills the field |
| saturated entries `__closure_sat_*` | link step | union of all signatures and least capture counts; needs the target's LLVM type and that it is defined |
| `__eco_type_roots`, its count, `__eco_program_info`, `__eco_init_globals` | link step | from names in key or name order |
| stub table | engine, as today | from the plan |

The descriptor's name lacks the arity, and today the first arity met wins. If two fragments disagree,
the split declines and the whole-module path runs.

Saturated entries are made in pass 16 today, so passes 17 and 18 still run over them. The link step
builds its functions in one small module and runs passes 17 and 18 on that before joining it.

**Rejected:** wrappers minted by the target's owner (doc 10). The owner does not know the demand, so a
new use elsewhere would re-lower it.

### 3.4 Whole-program stage, in order

1. Resolve symbols; check that the types on both sides of each reference agree.
2. Keep one copy of each duplicate; build program-owned IR.
3. Drop unused external declarations.
4. Reachability. 5. The equality-leaf fact, which depends on whether `Elm_Kernel_Utils_equal` is still
   declared **after** reachability. 6. Address-taken bits, capacity plan. 7. GC-free propagation.
8. Compaction. 9. Unit plan. 10. Split facts, base level; tier level later. 11. External names, data
   slices, stubs.

**In stage A**, steps 4 to 11 are today's code, unchanged, on the spliced module. **In stage B** they
run on summaries, and compaction runs on each unit's clone with "defined in the program" from the link
step. Compaction replaces one operation by one, so op counts and the plan do not move.

Today's module attributes and location come from the bundle's first fragment
(`detail::loadBundle`, `codegen/EcoProgramModule.h`); the splice keeps that rule.

---

## 4. The summary (stage B)

One per lowered fragment, written by the **same scan functions** the whole-module passes use,
refactored so both call them.

| Section | Content | Reader |
|---|---|---|
| Symbols | in fragment order: name, kind, defined, linkage; **header** (LLVM type and full attribute dictionary, interned); op count; `abiReason`; `loweredHash` | everything |
| Edges | per function: targets with kind (call, mismatched call, address); a separate flag for an unused `addressof` | reachability and capacity ignore unused ones, split facts keep them |
| Plan inputs | direct callees in op order, each once; which are certain to run; symbols named other than as callee | `buildUnitPlan` |
| Capacity | own bytes; per callee, whether in a loop, self; first "top" reason; the equality call as a conditional | `caphoist::solve` |
| GC-free | always poisoned; poisoned unless covered; has an equality call; defined callees | `gcfree::propagatePoison` |
| Split facts | small-leaf bit; instruction count against `ECO_CAP_INLINE_MAX_INSTS`; call-site count per callee | both levels |
| Closure demand | saturation signatures; capture counts; descriptors made | link step |
| Globals | name, header, `loweredHash`, symbols named by the initialiser, whether a root to register | data slices, `__eco_init_globals` |
| Externals | names | CGEN_102 |

**Headers are essential.** `buildModuleFromRoles` makes a declaration by cloning the owner's operation
without its body, so it carries all the owner's attributes. Without headers, every declaration in a
unit would force its owner's fragment to be parsed.

`loweredHash` is BLAKE3 of the operation printed as `unitContentDigest` prints, taken **before**
passes 19 to 21 stamp it.

**Tier-up.** Both fact levels (CGEN_107) derive from the same summary: the level changes only
`imports`, `leafMaxOps` and the solo threshold (`splitFactsParamsForLevel`). Tier facts stay built off
the critical path, as today. The counting forms of CGEN_108 are part of the lowering request and never
reach the summary.

**Files.** A lowered fragment has three separately readable parts: summary, functions, globals.
Globals are apart because a data slice takes its globals from nearly every fragment (slices are cut by
name hash), and it must not parse their functions to get them.

**Rejected:** one program-wide summary file (rewritten on every edit). It may return as an
accelerator if opening 575 files proves slow.

---

## 5. Keys and cache entries

### 5.1 Fragments

| Entry | Key (BLAKE3) |
|---|---|
| local facts | engine key, format version, BLAKE3 of the fragment's bytes, byte count |
| lowered fragment (stage B: with summary) | the above, and the record hash |

The back end hashes the bytes itself and ignores the bundle's index hash. Fragment names and positions
are not keyed. Both entries use the unit cache's file format: 128-byte header, payload digest, no
symlinks, the user's file only. New kinds: `CachedKind` 32 and 33.

### 5.2 Units (stage B)

The **unit key** is BLAKE3 of, in canonical order:

- for each member and import copy: name, role, `loweredHash`, final linkage, solo stamp, capacity and
  leaf stamps;
- for each declaration: name, header hash (array lengths as zero), whether defined in the program,
  stamps;
- module flags and module attributes; request lines (`appendUnitRequestKey`); engine key.

For a program-owned function, `loweredHash` is computed from its real IR, built in the link step.

A **memo table** maps unit key to IR digest: one file per engine key, about 0.8 MB for 12,350 units,
loaded at start and rewritten like the manifest. Concurrent runs may lose entries, which only costs a
digest.

**Storing rule.** Memo hit and object present: use it after today's pre-link check. Otherwise build
the module, **compute its digest, and store under that**. If the digest differs from the memo's claim,
the claim is removed and counted; test builds treat it as fatal.

**R-B37 must be narrowed.** Today a manifest hit whose object is absent stores under the manifest's
key without recomputing it. That is sound while the manifest holds only computed digests. With the
memo, a manifest key could be a claim. Manifest version 3 marks each key `computed` or `claimed`; a
claimed key with no object is recomputed.

### 5.3 Data slices

**The plan contradicts itself here.** Its keys section says "Code units only", but E1's central figure
for the data unit (570 ms) assumes slice keys that need no IR. With code units only, the figure is
today's 1,180 ms after an edit. This design gives slices the same kind of key: the slice's global
names, their `loweredHash` values, and the headers of what they name.

---

## 6. Trusted facts

A wrong GC-leaf or capacity fact can corrupt the heap.

| Danger | Prevented by | Detected by |
|---|---|---|
| Lowering read something not in the record (A, B) | the lowering receives only the record; one encoder for key and declarations | the twin; one perturbation test per row of 2.1 |
| Damaged or foreign entry (A, B) | payload digest, key in header, engine key | tamper tests per new kind |
| Summary disagrees with its IR (B) | same scan code; written in one step with the IR | on each late parse, recompute `loweredHash` and the scan of the needed functions and compare |
| Solver on summaries differs from the passes (B) | one solver core for both | verify mode |
| A fact is wrong but the object is an old, right one (B) | stamps are in the unit's IR digest, so objects are never shared across different facts | |

The backend already checks a covered function when it compiles it (CGEN_074). It does not check a
GC-leaf stamp on a *declaration*; that stays trusted, as today.

**In stage A the third to fifth rows do not exist**: facts are computed from the IR in memory.

**Verify mode**, `ECO_RUN_LINK=verify` (`ECO_RUN_LINK=whole` forces today's path): runs both paths and
compares every stamp, the reachable set, the plan as (unit id, head, member names), facts at both
levels, external names, program-owned IR, and every unit and slice digest at both levels. Any
difference is fatal. Stub numbers follow module order and appear in no object, so they are compared by
name. The same comparison is a tool mode, `eco-native-lower-check --split-check`.

**Perturbation tests** change one thing outside a fragment and require a miss: a closure target's
type; a CAF made impure; a CAF made an ordinary function; a new address use of an unwind callee; the
only outer call removed; `eco.list_chunks` toggled. The reverse is tested too: a body edit must
**not** miss other fragments.

---

## 7. Unit modules, late parsing, memory

**Stage A** changes nothing here. The spliced module is frozen as today, and CGEN_106 and
`cloneUnitModule` hold as written.

**Stage B:**

- `SplitFacts` stops holding one module (`src`, `nodes[i].op`). It asks an `IrSource` for
  `definition(node)`, which may parse, and `header(node)`, which never does. The whole-module path has
  its own implementation.
- Each fragment has a once-latch. The first compile thread that needs it parses it, holding no other
  lock, and publishes the module by release store. After that the module is **never changed**. Threads
  cloning other fragments are not disturbed. Tier threads parse for themselves and wait only on a
  parse in progress; HEAP_106's rule about waiting must be re-checked for that wait.
- The unit builder clones in the canonical order of `unitModuleRoles`, then applies linkage and stamps
  to the clones, in the order passes 19 to 21 append them.
- **The bundle stays in memory for the run** (23 MB for the compiler). It is already read into private
  memory, never mapped (`jit/EcoRunDriver.cpp`, near line 1115), so deleting the input is harmless.
- **Eviction between summary and parse:** re-lower the fragment from the bundle and its record, both in
  memory, and compare its `loweredHash` values with the summary in use. Equal: go on. Different: stop
  with 125 (D3).
- **Start-up** needs summaries, the link step and the globals of missed slices; about two units are
  lowered before `main`.
- **Exit:** a parse in progress follows `ProgramModuleLoad::stopForExit`.

---

## 8. Ruling M32 (1)

### 8.1 What is reversed

| Part of the ruling | Stage A | Stage B |
|---|---|---|
| Parsing and verification of the whole input up front | reversed for unchanged fragments; their lowered form is loaded instead | reversed |
| The whole-program pipeline up front | the local passes run up front, on changed fragments only; the whole-program passes run up front, on the whole program's IR | whole-program passes run up front, on summaries |
| Whole program in memory before `main` | **kept** | reversed |
| Only LLVM work is lazy | **kept** | reversed: MLIR parsing also becomes lazy |

Kept in both: the lazy unit (M32 (2)), lowering at the requested level (M32 (3)), static units computed
before `main` (M33h), data never lazy (M33i), failure code 125 (M33g), AOT unchanged (M33j).

Stage A has a precedent. The program cache (U10 to U12) already skips parsing, verifying and lowering
when the whole input is unchanged; A does the same per fragment. That may mean A needs no reversal at
all, but the reading is the user's to make, hence D1.

### 8.2 Smaller designs

| Design | Reverses M32 (1)? | To `main` after e1 | Saving |
|---|---|---|---|
| Keep everything; add data-slice keys only | no | about 10.3 s | 0.6 s |
| The same, and parse fragments in parallel | no | about 9.8 s **[E]** | 1.1 s |
| **Stage A** | partly, or arguably not | 4.4 s **[E]** | 6.5 s |
| Stage B | yes | 3.3 s | 7.6 s |

Stage A, in ms. Rows without a mark are E1's.

| Part | Low | Central | High |
|---|---|---|---|
| Read, hash, records | 38 | 38 | 128 |
| Load, check, parse and splice lowered fragments **[E]** | 700 | 1,200 | 3,700 |
| Lower changed fragments | 40 | 40 | 40 |
| Passes 19 to 21 | 870 | 870 | 870 |
| Compaction and freeze | 243 | 243 | 243 |
| Unit plan | 810 | 810 | 810 |
| Engine creation with split facts | 520 | 520 | 520 |
| Stubs | 90 | 90 | 90 |
| Program-owned IR | 20 | 50 | 200 |
| Data unit (low and central need slice keys) | 570 | 570 | 1,170 |
| **Total** | **3,901** | **4,431** | **7,771** |

The high load figure is one thread: `eco-run-tiering-12` measured 3.1 s for an 82 MB module, scaled to
today's 99.5 MB. Low and central assume 575 independent fragments parse well on several threads
(this machine has 12). Contention in MLIR's shared attribute tables could spoil that.

### 8.3 T13

**Not needed.** All 11,604 descriptors are in the pool with no duplicates, and all globals go to one
data unit (E1). It returns only if `eco make` ever compiles fragments separately.

---

## 9. `eco make` stays byte-identical

`eco make` keeps the whole-module pipeline; the split driver is reachable only from
`jit/EcoProgramLoader.cpp`. Shared code changes only by P1 to P5 and, for stage B, by moving scans into
functions both paths call.

P2 is the one change that could reach AOT output, since the domain's id is translated to LLVM
metadata. It should not affect objects **[I]**; the AOT hash gate decides. If it does, drop P2 and
rewrite the domain when a unit is cloned, which is JIT-only.

---

## 10. Invariant amendments

Quotes are from `/work/design_docs/invariants.csv`. **JITC_004 has no row**: the tiering plans reserved
the number and never used it. Rows marked B change only with stage B.

| Row | Current text | Proposed text |
|---|---|---|
| CGEN_117 | "every reader merges through eco::loadProgramModule … No reader parses front-end output any other way." | "… except eco-run's split loader (CGEN_119), which parses single fragments, checks shared symbols for equality across fragments in its link step, and falls back to eco::loadProgramModule." |
| CGEN_081 | "it runs the pipeline with eco::closedWorldPipelineOptions (roots main and __eco_init_globals)" | add: "or, on the split path, the same passes with the same options: the local ones per fragment, the whole-program ones once over the program (CGEN_119)" |
| CGEN_111 | "yields unit modules, data slice modules and tier-1 unit modules that print identically to a fresh prepare" | add: "A program assembled from cached lowered fragments does too (--split-check)." |
| CGEN_102 | "the external declarations of the LLVM-dialect module after the MLIR pipeline (eco::externalDeclarationNames …) are checked against the table before anything is linked" | B: "… of the LLVM-dialect program (from its module, or the union of its fragments' summaries less the names the program defines) …" |
| CGEN_106 | "The JIT runs the whole-program MLIR pipeline closed world once and then never changes the LLVM-dialect module (after compact calls). buildUnitPlan cuts it into units deterministically from that module alone" | A: "The JIT obtains the lowered program once, from the whole-program pipeline or from lowered fragments (CGEN_119), and then never changes it. …" B: "… from that program's IR or its summaries, which give the same plan. A fragment parsed late is a module of its own, published once and never changed." |
| CGEN_083 | "a lazy JIT unit is built by cloneUnitModule, which clones and never changes the source module" | B: "… the source modules, which may be several" |
| CGEN_107 | "cloned by buildUnitModuleFor from the frozen module with split facts built at eco::jit::kTierUpLevel" | B: "from the frozen module or modules …" |
| CGEN_072 | "produced by EcoGcFreePropagation, the LAST pass of buildEcoToLLVMPipeline (no body-changing pass may follow it)" | B: add "On the summary path the same solver decides from summaries scanned from the final bodies, and the stamps are put on unit clones; no body changes between the scan and the clone except compaction." |
| CGEN_074 | "computed on the final llvm-dialect MLIR by EcoCapHoistPlan (the last pass of buildEcoToLLVMPipeline)" | Correct now: it is **not** the last pass; EcoGcFreePropagation follows. B: add the same sentence as CGEN_072. |
| JITC_001 | "the content digest (BLAKE3 of the unit module printed in generic form …: the same module object that is then lowered …)" | A: name the new kinds. B: "The digest may be found through the unit-key memo. A memo digest is only used to look up; an object is stored only under the digest of the module that was lowered." |
| JITC_003 | "published by rename only after the engine linked and published its unit" | add: "Fragment entries are queued only after the engine's start succeeded, like program items, and have a size cap of their own." |
| JITC_005 | "at most one prepared set of one input" | unchanged in A. B: "the module item may be a list of lowered fragment keys instead of the module" |
| JITC_006 | "a hit whose object is absent stores the newly lowered object under the manifest's key (coordinator ruling R-B37 …)" | B: "… if that key was computed from a module; a key taken from the memo is recomputed first" |
| JITC_002 | rule 6, on the program key | extend rule 6 to the fragment, record and unit keys: no environment variable or file is read |
| CGEN_108, CGEN_118 | | no change |

New rows (119 and 008 are the next free numbers today):

- **CGEN_119, LOWERED FRAGMENTS.** "A lowered fragment is a function of its bytes, its interface record
  and the engine key only. The lowering is given the record and nothing else of the program.
  Program-owned IR is made only in the link step. Unit and slice modules print identically to the
  whole-module path's. eco make never uses it."
- **JITC_008, FRAGMENT ENTRIES.** Kinds, keys and checks of section 5.1; a bad entry is a miss; before
  `main` any failure falls back to the whole-module path. For B: the eviction rule and the memo.

---

## 11. Steps

**Short tier** (after every step): build; AOT object hashes identical; `--split-check` on the compiler
and fixtures, once A3 exists; the JIT end-to-end suite; plus the step's own gate. **Full set** (at the
steps marked, and before anything is offered for commit): also `full`, bootstrap, the tier legs,
`jit-locality` with unchanged miss counts, `--program-items-check`, `--data-slices-check`,
`--split-check` over the 27-edit corpus, and the no-edit warm run (first 0.88 to 0.90 s, second 0.83
to 0.87 s, unloaded machine).

**Replaced by the user on 2026-12-26:** quick and light tests throughout part 06, the heavier ones saved for the end. After a step:
build what changed, then the step's own gate on a few small programs and once on the compiler. From A3 on that gate is
`--split-check`. Everything else in the two tiers above, and the tamper, thread sanitizer and timing runs, is one pass at the end
of part 06, or before a commit is offered if that comes first. "Full set" in the table no longer applies. The split stays off by
default until that pass, so "on by default" in A6 and B5 waits for it.

| Step | Content | Own gate | Saving after e1 |
|---|---|---|---|
| **A0** | Measure: write today's lowered compiler as 575 fragments with a scratch tool, load in parallel. **Stop and report if over 2.5 s.** | the number | none |
| **A1** | P1 to P5 on the whole-module path | unit digests: identical, except the domain id from P2 | none |
| **A2** | Local facts, exchange, record; perturbation tests at record level | facts equal those the whole-module path sees at passes 9 and 12 | none |
| **A3** (= E3) | Split driver, link step, splice, `--split-check`. Off by default. **Full set.** | every unit and slice digest identical at both levels | none |
| **A4** (= E4, part 1) | Fragment entries, fallback, tamper and perturbation tests, `ECO_RUN_LINK` | cold filling run not slower than 12.4 s by more than 3 % | about 5.9 s **[E]** |
| **A5** | Data-slice keys from global hashes | `--data-slices-check` | about 0.6 s |
| **A6** | On by default; size cap; the timing table of E1 again. **Full set.** | no-edit run not slower | |
| | **User decides D2 on A6's figures** | | |
| **B1** | Shared scan functions; summaries written, not used | verify mode: every fact equal | none |
| **B2** | Plan, solvers and split facts on summaries, still beside the IR | the same, both levels | none |
| **B3** | `IrSource`, headers, late parsing, eviction rule; thread sanitizer legs | digests; eviction and deleted-input tests | about 0.8 s |
| **B4** | Unit-key memo; manifest version 3 | tamper; false claim removed | small before `main`; saves clones after it |
| **B5** | Program set refers to fragments; on by default. **Full set.** | no-edit run; memory use | about 0.3 s, and memory |

The B savings split the modelled 1.1 s; the split between steps is a guess.

---

## 12. Risks

| # | Risk | Settled by |
|---|---|---|
| 1 | Lowered fragments do not load fast enough in parallel; at the high figure A saves only 3.1 s | A0, before any other work |
| 2 | An outside read nobody listed. E1 missed two that this reading found (`emitSatBegin`, the alias domain); there may be more | A3's twin over the compiler and the corpus; passes get no access to the program |
| 3 | A cold filling run gets slower: 575 pipelines, each declaring about 150 runtime functions and erasing most | A4's gate. Fallback: fill from a background job after `main` |
| 4 | Two lowering paths drift apart | verify mode in the full set; one implementation of each pass |
| 5 | Wrong cached fact corrupts the heap (B) | section 6; and D2, which may avoid B entirely |
| 6 | Late parsing races with cloning (B) | modules published once and frozen; sanitizer legs |
| 7 | Cache growth: each edit adds changed fragments and still writes a full program set | own cap; B5. For A, consider not storing the module item when all fragments are cached |
| 8 | Little gain in proportion: the front end takes about 31 s after e1, so edit-to-`main` falls from 42 s to about 35 s with A | the user's judgement in D1 |

---

## 13. Where the plan, doc 10 or the invariants are wrong or short

1. Plan, keys: "code units only" conflicts with E1's data-unit figure (5.3).
2. Plan and E1 leave open whether compaction could move into the local stage. It cannot (2.1).
3. E1's audit misses the body-level read in `emitSatBegin`. It records that alias scopes are made in
   module order, but not that there is one domain per pass run (2.4).
4. Doc 10 §5 has wrappers minted by the target's owner and a globals initialiser per unit. Neither
   fits `eco run`: demand is unknown to the owner, and there is one data unit.
5. Doc 10 §5 and the plan treat reuse and summaries as one design; they separate (section 0).
6. CGEN_074 calls EcoCapHoistPlan the last pass; it is not.
7. JITC_004 is cited in plans but has no row.

## 13a. A0 as measured, and what it corrects (2026-12-25): go

A scratch tool lowered the compiler's bundle (577 fragments, 23 MB) with today's pipeline and wrote the result as one
bytecode file per fragment: the fragment's own symbols, a full copy of each helper the back end made that it reaches, and
declarations of the rest. 106 MB in all, against 102 MB as one module. Then a new process read, hashed and parsed the files
into one context and spliced them into one module. The test gates were running on the machine, so these are upper bounds;
they are to be repeated on an idle one. The files were in the page cache. **Repeated on an idle machine (2026-12-26): 0.80 to 0.85 s
on 8 threads, 1.05 s on 4, 3.2 s on 1, over three runs each.**

| Threads | Parse | Splice | Total |
|---|---|---|---|
| 1 | 3.5 s | 0.07 s | 3.6 s |
| 4 | 1.1 s | 0.07 s | 1.2 s |
| 8 | 0.85 s | 0.07 s | 0.9 s |
| 12 | 0.95 s | 0.07 s | 1.0 s |

One module on one thread takes 3.8 s. The limit was 2.5 s and the central estimate 1.2 s. The shared attribute tables of
the context do not spoil it; 8 threads are the best here.

1. **P2 must cover the scopes too, not only their domain.** 150 of the 9,627 dropped copies were unequal, all of them
   `__eco_list_append_k*`: `SpanToLLVM` makes each alias scope with a new distinct id, so two lowerings of one helper never
   compare equal, and the link step would refuse them. In a helper that several fragments copy, a scope needs an id made
   from the helper's name and its number in it. Section 2.4's "scopes stay distinct" holds for the program's own functions.
2. **The link step has more to build than the table in 8.2 allows for.** 29,700 ops, 10 MB as bytecode, belong to no
   fragment; I take most to be the saturated entries (not counted by kind). "Program-owned IR 50 ms (20 to 200)" is
   probably too low, and A3 must measure it. Loading leaves about 0.3 s of the central estimate for it.

**A1 is done in a copy of the sources (2026-12-26), not in the tree yet:** P1, P2 with point 1 above, P4 and P5. P3 is a check of
the link step and comes with A3. `eco-boot-native` makes the same executables with and without them, byte for byte: of the
compiler, and of 245 of the 1,960 test programs (every eighth). All 9,627 dropped copies are equal now.

P4 analyses every candidate before it rewrites any; before, each was rewritten before the next was looked at. It also refuses a
candidate whose element is defined by the very operation the push goes in front of, which used to give invalid IR.

**A1 is in the tree (2026-12-26).** Checked there by the light rule of section 11: executables of the old and the new back end are
equal for the compiler and for 89 small programs.

**A2, first half (2026-12-26, in the same copy): passes 1 to 9 are local.** Each of the compiler's 577 fragments was run alone
through them and compared with the whole program, function by function in printed form: all 64,288 are equal, and so are the 722
pure constants and the 30 functions chosen for the unwind rewrite (of 86 candidates). 89 small programs agree too (12,945
functions, 15 unwinds). Two controls fail as they should: without the unwind decision 88 functions differ, and without the
declarations 20,744. On 8 threads: parse 0.2 s, passes 0.4 s, exchange 0.01 s, passes again with the decision 0.4 s.

This changes 2.3: **types come from the definitions, not from the uses.** Right after parsing, a fragment says what it defines
(name, eco type, `eco.caf_memo`, whether `eco.list_chunks` occurs). The declarations of outside functions are made from that, so
they are exact, and the passes see what they see today. It makes one more round, before the local facts: signatures (key: the
fragment's bytes), then local facts (key: the bytes and the outside types), then the record. A changed type re-lowers the
fragments that name the function in any case.

In A1's P4 all bodies are now rewritten before any call is wrapped, so the result does not depend on the order of functions.

Left of A2: the record's encoding and hash, the perturbation tests, and purity as passes 10 and 11 leave it (here it was taken
after pass 9 on both sides).

**A2 and A3 are done (2026-12-26), in the tree.** `codegen/EcoProgramParts.{h,cpp}` (`lowerProgramInParts`) lowers each fragment
against its `PartInterface`; `linkProgramParts` (`Passes/EcoToLLVM.cpp`) makes the program-owned IR; `buildEcoToLLVMPipeline` is
now three stretches, early and late per part and the program's. Nothing uses it but `eco-native-lower-check --split-check`.

- **The compiler:** 85,118 units at both levels and 32 data slices print identically, locations included. So do 89 small programs.
- **`--split-check=shatter`** cuts any program into one fragment per top-level op, so that every reference crosses fragments. It
  was needed: no front-end program tried notices when purity of constants is withheld, and a shattered codegen test does. 415
  programs (the 89, and `test/codegen`) are identical; 51 are invalid on purpose or do not lower, and 51 are declined, for ops
  without a name, `llvm.func` definitions or undefined names, none of which the front end emits.
- **Controls:** withholding the unwind decisions, the purity or the call signatures of all but one part makes the check fail.
- The whole-program path makes the same executables as before (the compiler and the 89).

Times for the compiler, 12 threads, nothing cached: parse 0.17 s, early passes 0.43, exchange 0.05, late passes 4.95, splice 0.12,
link 0.53, whole-program passes 1.09. 37 of 577 fragments run the early passes twice.

What differs from the sections above:

1. The interface also lists the fragment's **own** functions chosen for the unwind rewrite, since the uses elsewhere decide it.
2. Purity is taken after pass 11, not 9, because the span templates can change a body. The passes from 12 on start from there.
3. Descriptors, signatures and capture counts are recorded by the part (`PartProducts`), and the descriptors are remade by the
   link step. It does not run passes 17 and 18 on the saturated entries: they hold nothing those passes look at.
4. **The link step takes 0.53 s, not 0.05,** so the estimate for a small edit is about 0.5 s too low until this is made faster.
   Most of it should be the 29,700 ops of point 2 of A0 (not measured by part).
5. Function indices differ from the whole-program path (the order of top-level ops), and so do stub numbers. Units, their
   numbers and their keys do not.

Left of the step: a program lowered in parts has not been *run* yet; that comes with A4, which connects it to `eco run`.

### A4 and A5 as built (2026-12-26)

- **Switch.** `ECO_RUN_LINK=parts` turns the split on, `verify` lowers in parts and whole and fails the load if the two
  differ, `whole` is today's path and still the default. Another value is an error. `verify` does not read the program
  entry, since it would then have nothing to check.
- **Entries.** Three kinds, not two: `PartSymbols` (32), `PartFacts` (33) and `PartLowered` (34), under
  `<build id>/parts/`. They have a limit of their own, 512 MB, and are written only after the engine has started. A
  fragment with all three is never parsed in its source form.
- **Keys.** A test that leaves the interface out of the key fails in 24 of 32 one-fact changes (closure target's type,
  constant made impure or ordinary, list function used as a value, `eco.list_chunks`); with it none fails. Pairs of edited
  Elm programs do NOT show this: the front end writes nearly all such changes into the using fragment's bytes. The cases
  are `test/jit/JitPartsTest.cpp`.
- **Data slices (A5) differ from 5.3.** No hash per global is stored. The slice's module is still built, and its digest is
  taken from its structure, printing each attribute and type once (`moduleStructureDigest`). CPU time 3.1 s to 1.1 s. It
  needs no trusted state. Sharing the slice plan out over threads gained 0.03 s and was dropped.

Compiler, 12 cores, 8 compile threads, `.mlir` to start, seconds:

| | whole | in parts |
|---|---|---|
| nothing cached | 13.3 | 12.4 |
| nothing changed | 0.91-0.98 | 0.91-0.99 |
| edit that adds 10 of 587 fragments | 11.7-11.8 | 4.9-5.1 |

Of the 4.9 s: lowering in parts 2.4 (loading the lowered fragments 0.9, whole-program passes 0.7, link step 0.5), data unit
0.95 (of which linking its objects 0.5), unit plan 0.8, split facts 0.45. The cache directory grows from 254 to 402 MB.

A short run does not store the program entry (about 100 MB, written in the background at low priority), so the next run of
the same program is not a "nothing changed" start. "Short" is longer than it sounds: a compile of 9 s after the start did
not store it either, with the split or without. B5 is to remove this.

### B1 and B2 as built so far (2026-12-26)

- **One scan.** `symscan::scanSymbol` (`Passes/EcoSymbolScan.{h,cpp}`) reads a function once: the symbols it refers to and
  how, its calls in order (in a loop, certain to run, through an address), operation counts, own allocation bytes. The
  reachability, capacity and GC-free passes, the unit plan and the split facts all work from it, for `eco make` too. The
  scan holds nothing that those passes change, so one scan serves them all (`EcoPipelineOptions::scan`).
- **Same output.** Against the tools from before: lowered modules and unit plans equal for 89 programs and the compiler
  (alias scope ids left out, which A1 renamed), machine code byte-identical for the 89 programs at `-O0` and `-O2`.
- **Time.** Unit plan 0.83 s to 0.15 s (0.38 s of it from no longer building attribute dictionaries), split facts 0.45 s to
  0.29 s, whole-program passes 0.96 s to 0.65 s. Compiler after an edit: 4.9 s to 4.0 s.
- **Measuring.** `ECO_REACH_STATS`, `ECO_CAPHOIST_PLAN_STATS` and `ECO_GCFREE_PLAN_STATS` turn the run cache off, so a run
  with them never shows the time after an edit.

### B3 as built (2026-12-26)

- **Deferred bodies, not an `IrSource`** (differs from section 7). MLIR's `BytecodeReader` can leave out the bodies of
  isolated ops and read one later. Every top-level op of the program exists with all its attributes, and
  `DeferredBodies` (`Passes/EcoDeferredBodies.h`) fills in a function's body when a unit is cut that needs it, under a lock
  per fragment. No separate headers, no re-lowering, no eviction rule: a run keeps the bytes of its fragments in memory, so
  nothing can go missing. D3's exit code 125 is needed only if checked bytes cannot be read.
- **The scan is the authority.** A function that has not been read looks like a declaration. Whether one is defined is asked
  of its scan (`ProgramScan::defines`). The scans are kept in the `PartLowered` entries (version 2), and those of closure
  descriptors are made again, because the link step makes the descriptors again.
- **Copies.** Definitions that occur in several fragments are read and compared, as before. No digest is trusted.
- **Compact calls** are made in a function when it is read. A scan is from before that, so calls of outside functions are
  `Call` edges in split facts made from it and `Address` edges in those made from the module. No unit differs.
- **Checked:** `--split-check` makes the second program's units as a run does; 356 checks on 89 programs and the compiler
  (86,239 units, two levels) identical; `eco run` on the 89 programs cold, warm, damaged and `verify`; compiler output equal.
- **Not checked yet:** thread sanitizer (heavy pass).

Compiler after an edit, `.mlir` to start: 3.8 s to 2.7 s. Loading the lowered fragments 0.86 s to 0.32 s, splice, link and
whole-program passes 0.97 s to 0.85 s, split facts 0.29 s to 0.06 s. Of the 2.7 s, 1.0 s is the data unit.

### B5 as built, and B4 left out (2026-12-26)

- **Recipe.** The module item of a program lowered in parts is a line of text with a digest of its fragments' keys. The
  background load lowers the program in parts from the cache, which is what a start after an edit does. If fragments are
  gone they are lowered again there, so the set does not depend on them and needs no eviction rule. A recipe is only loaded
  in parts, and a stored module only falls back to the whole pipeline.
- **Compiler, nothing changed:** a run of `--version` takes 1.7 s in all and 1.6 GB, was 4.1 s and 2.8 GB. The module is
  there after 1.5 s, was 3.8 s. Start 1.05 s, was 0.94 s, because the load runs beside it.
- **Short runs store their set.** The 3 s run after an edit stores all of it.
- **On by default** for the heavy pass, with `ECO_RUN_LINK=whole` as the way back.
- **B4, the unit-key memo, is not built.** A compile right after an edit takes 7.3 s, one with nothing changed 3.4 s; 1.8 s
  of the difference is before `main`. Cloning and digesting units to look them up is 4.5 s of processor time over 8 threads,
  so B4 would save about half a second, at the price of keys that are claims and must be checked. For the later pass.

### Heavy pass (2026-12-26)

With lowering in parts as the default. **Passed:** `full` (its `eco run` step after the fixes below); bootstrap; the `eco run` E2E
corpus (1,736 programs); the host tests plain, forced, drained and tiered; code locality; the four thread sanitizer programs,
`jit-bodies-tsan` among them, which is new; `--program-items-check` and `--data-slices-check`; the 27 edits of the compiler, each
warmed by the unedited one (`--split-check` identical, mostly 1 to 5 of 587 fragments lowered again, at most 16); 89 programs with
cold, warm, damaged and missing entries and recipes.

**Found and fixed:** a bad plan or facts item made the whole set of a recipe a miss; `EcoProgramParts.cpp` was in the library that
`eco` links, without the bytecode writer it needs. It is now in `EcoProgramLoader` only.

**Tier legs over the whole corpus:** tier-half, tier-drain and tier-default pass. The others fail on tests that fail without
part 06 too:

- `LiveHttpUpgradeGoneTest` hangs at times (tier-all, tier-rtdyld, both tiny-nursery legs). It also hung on an older `eco-run`.
- **Tiny nursery (tier-gc, tier-gc-caf0): `FlateNativeTest`, `HashedViewTest` and `HashTypedTest` print wrong results.** So do
  native executables from the compiler of before part 06, with `test/support/heap-tiny-nursery.json`. Mended on 2026-12-27:
  not the runtime but the lowering, where a String fold kept its old position across the nursery check that capacity
  hoisting puts before a covered callback (SPAN_009; `plans/incremental-build-costs-00-master.md`, "The tiny-nursery
  failures").
- Four `WebSocketHttp2*` tests have `CHECK-NOT: failed`, and a GC statistics line that only these legs print had
  `(failed 0)` in it. The line was reworded on 2026-12-27.

**Compiler, `.mlir` to start / whole run, idle machine:**

| | whole | in parts |
|---|---|---|
| nothing cached | 12.3 s / 27.2 s | 11.0 s / 24.7 s |
| small edit, `--version` | 10.8 s / 16.6 s | 2.9 s / 3.1 s |
| the same again | 10.7 s / 16.4 s (1.0 s / 4.1 s if a run was long enough to store the module) | 1.1 s / 1.7 s |
| wide edit (193 of 577 fragments) | 11.9 s / 17.5 s | 7.8 s / 8.0 s |

## 14. Not verified

- Everything marked **[I]** or **[E]**.
- That every location in front-end output is unknown. If not, first-copy rules could differ between
  paths, because digests include locations. The twin would show it.
- That descriptors for one wrapper never disagree on arity in real programs.
- Behaviour on macOS and Windows, where the engine is eager; the split is off there.
