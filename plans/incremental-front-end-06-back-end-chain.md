---
status: partial
updated: 2026-12-26
remaining: "E1 is done: go. The user approved stages A and B (D1, D2). Stage A: A0 is measured (go), A1 is done and A2 half done, both in a copy of the sources outside the tree; results in the E2 design, section 13a. Left: the rest of A2, A3 to A6, then stage B."
---

# Part 06: the back end lowers only what changed

Part of `incremental-front-end-00-master.md`. Cache design: the section "The cache design: one
chain of hashes" in the master plan. **Starting design:**
`design_docs/incremental-builds/10-thin-link-design.md` §5 ("TL3: the back end, two-stage
per-unit lowering"), which already sets out this split with its summary, solve order, per-fact
treatment and owner rules. Background on the JIT: `plans/eco-run-jit-05-lazy-engine.md`,
`eco-run-jit-13-warm-start-cache.md`, `eco-run-jit-14-*.md`, and
`eco-run-tiering-12-lazy-cached-startup.md` (the program cache and manifest, its measurements,
and its analysis of a per-unit pipeline: C8 and §B5); invariants JITC_001 to JITC_006,
CGEN_072, CGEN_074, CGEN_081, CGEN_083, CGEN_102, CGEN_106 to CGEN_108, CGEN_111, CGEN_117.

Requires: part 04 steps C0 to C3 (bundles; done), part 03 steps B7 and B8a to B8d (done), and
part 02 with native type descriptors on (done). It does not need part 04 steps C4 to C7 or part
05. Part 02's step T13 was listed here because descriptor copies in several lowered fragments
had to link as one; part 04's decision D6 since put descriptors in a pool, one copy each, so
E2 decides again whether T13 is needed. Part 05's step M-1 renames 14 operations once: baselines
taken before it are taken again after it.

**Reviewed 2026-12-22** against part 04 as built, the rebase onto master (tiering, the program
cache and manifest) and part 05's changes; the corrections are in the text below.

**This part is a research stage.** It restructures the back end, and nothing here is buildable
before the design step E2 is accepted. Two reviews against the code shaped this version.

## Goal

On a warm `eco run` **after a small edit**, the back end runs its per-function lowering only for
the fragments that changed. Unchanged fragments' lowered form and summaries come from a cache.
Their bytes are still read and hashed on every run, and a fragment is still parsed whenever one
of its functions is needed for a unit that misses the object cache.

The rerun with no edit is already fast and is not this part's target: it must not get slower.

`eco make` output must stay byte-identical throughout: ahead-of-time builds share this pipeline.

## What a warm run does today

**With no edit.** The run hits the program cache (JITC_005), which is keyed by a hash of the
input file's bytes: parse, the lowering pipeline, the unit plan and the facts are all skipped.
The manifest (JITC_006) also skips building and digesting unit modules. Measured on the compiler
(`eco-run-tiering-12`): time to `main` 16.3 s before, 0.60 s after.

**After any edit.** The bundle's bytes change, so the program cache and the manifest miss as a
whole, and the run does all of this:

1. Parse the whole module.
2. Run the whole eco-to-LLVM-dialect lowering on it: 22 passes over the entire module.
3. Freeze the module. Plan units, check kernel names, compute the split facts (solo callees,
   import candidates), build the stub block and the data slices.
4. As each unit is first needed: clone its module from the frozen one, digest it, look up its
   object, and lower and compile it on a miss. Most units hit, because the object cache is
   keyed by unit content.

Measured on the compiler's optimized MLIR (`eco-run-tiering-12`, step S0): parse and verify
0.95 s, the pipeline 6.81 s (of which the per-function passes are 5.8 s), the plan 0.49 s. Its
final cold path on a small program: parse 0.9 s, pipeline 5.9 s, data unit 0.8 s, engine 0.5 s,
plan 0.4 s, 8.7 s to `main`. **The run this part targets, warm object cache with a missed
program cache, has never been timed**; E1 times it.

So what an edit still pays is steps 1 to 3 over the whole program. The manifest already keys
units without building their IR, but only inside one program set and by unit id, and unit ids
follow a walk from `main` (CGEN_106), so they move after an edit. This part's unit key must be
based on content, not on ids.

## Which passes are whole-program

From the second review's reading of all 22 passes (to be confirmed by E1):

| Kind | Passes |
|---|---|
| Per function, no outside input | most of them: joinpoint normalisation, fold-project, GC prepare, tail conversions, and others |
| Per function, but read declarations or module-level switches from outside the fragment | PAP simplification (looks up the closure target; silently skips when absent); control flow to SCF (checks whether the kernel equality function is declared); GC-leaf call marking (reads kernel stub facts); span lowering; the undefined-function check (needs every callee declared; fragments carry kernel declarations but none of other fragments' symbols); call compaction (depends on which callees are declarations) |
| Per function for bodies, whole-program for module-level products | the main eco-to-LLVM pass: saturation statics, wrapper and descriptor deduplication, type roots, the globals initialiser, the string counter (removed by part 03 B7) |
| Cross-function | list templates, phase 2 (rewrites callers in other functions; switched on by one attribute anywhere in the module); span templates (create shared helpers by name) |
| Whole-program, summarisable | reachability, capacity-hoist planning, GC-free propagation; then unit planning and split facts |

This matches doc 10's cut: a local stage up to and including tail conversions, then a
whole-program stage.

## Why this is hard

- **Units are cut from the output of the lowering.** To skip the lowering for an unchanged
  fragment, its lowered form must come from a cache.
- **The local stage reads things from outside the fragment** (second and fourth rows above).
  Each fragment must be lowered against an explicit **interface record**: the declarations it
  references, with the attributes the passes read, and the program-wide switches. That record
  is part of the lowered fragment's key.
- **Some facts are trusted without a run-time check**: whether a function is a GC leaf, whether
  a capacity check is covered. A wrong one can corrupt the heap.
- **The lowering creates functions and globals no fragment owns:** the globals initialiser, the
  type roots, shared closure wrappers and template helpers, the stub table. The whole-program
  stage must build their IR, and every data slice that misses needs its globals' lowered
  definitions (slices are cut by name hash, CGEN_106; on a hit only the names are needed), so
  summaries must carry lowered global definitions.
- **Start-up needs the whole program's shape** before `main`: every function's name, position and
  ABI fitness for the stubs, every external declaration (CGEN_102), every global.
- **A unit is not inside one fragment.** It can hold members from several fragments and copies of
  bodies imported from others. On a miss, every fragment holding a member or an import copy must
  be parsed, and the unit module cloned from several modules.
- **The module is frozen while compile threads clone from it** (CGEN_106). A fragment parsed late
  must be a separate module, parsed without disturbing threads that are cloning.
- **Tier-up is on by default** (CGEN_108). It clones a unit again from the frozen module with
  tier-up-level facts (CGEN_107); its objects are cached as their own entry kind (JITC_001) and
  the tier facts are a cached program item. Summaries must therefore support both fact levels.
- **Front-end fragments and JIT units are different groupings.** On the compiler, the bundle has
  539 code fragments, 32 descriptor-pool fragments and one link fragment (574; part 04 C2). The
  JIT has 76,820 code units over about 84,220 functions, and 32 data slices (part 03 B8d). A
  JIT unit is a function with its sole-caller tree and import copies, and both cross home
  modules. Kernel declarations repeat across fragments (663 copies of 121), and the pool and
  link fragments are rebuilt on every build.
- **A per-unit pipeline reverses user ruling M32 (1)** ("parsing, verification and the
  whole-program MLIR pipeline stay up front"; `eco-run-tiering-12`, C8 and §B5). That needs the
  user's word.

## Direction

| Stage | Runs on | Cached as |
|---|---|---|
| Local lowering | one fragment and its interface record | the lowered fragment, and a **summary**: its symbols, positions and ABI facts, external declarations, lowered global definitions, call edges, a hash of each function's lowered IR, and the per-function inputs of every whole-program decision |
| Whole-program stage | the summaries only | recomputed every run: reachability, capacity and GC facts, the unit plan, split facts, the stub table, the data unit, and the IR of program-owned functions |
| Unit lowering | the lowered fragments holding the unit's members and import copies, parsed on demand into their own modules | an object, in the existing cache |

Keys:
- **Lowered fragment and summary:** the hash of the fragment's bytes, recomputed by the back end
  on every run and not taken from the bundle index; the hash of its interface record; the JIT's
  engine key (build ids, target, lowering options, keyed environment variables); the format
  version.
- **Unit:** for each member and import copy, the hash of its lowered IR (from the summaries; for
  program-owned functions, from the whole-program stage); the type and attributes of each
  declaration it carries; the whole-program facts and module flags it consumes; the lowering
  request; the engine key. A unit lookup becomes two lookups: this key to the unit's IR digest,
  then the existing object entry. Code units only. Whenever the object misses, the real digest
  is recomputed from the module that is lowered, so an object is never stored under a digest that
  was only claimed (JITC_001).

Front-end hashes play no part in these keys beyond the fragment's own bytes. The weak points are
the back end's summaries and the unit-key memo, not the front end's keys.

## Steps

| Step | Content | Checked by |
|---|---|---|
| **E1** | Check doc 10 §5 against today's code, pass by pass (the table above is the starting point): what each reads and writes, per function and across functions; which symbols it creates. Timers exist for split facts, the stub block, the data unit and each pass; add one for the unit-module clone. Time one `eco run` of the compiler **after an edit** (object cache warm, program cache missed): parse, each lowering pass, and those. Also record the no-edit warm run as the figure that must not regress. Corpus builds use their own `ECO_HOME` until part 05 step M-1 (g) fixes the package-cache race. Count, over the edit corpus, how many fragments a typical edit's missed units touch. | The audit as a table. **Go/no-go:** today's cost of parse plus lowering, minus the modelled warm cost of the new path (hashing all fragments, loading summaries, the whole-program stage, building program-owned IR), is at least 1 s and at least a quarter of time-to-`main` on the run after an edit. |
| **E2** | Design, written and reviewed: the interface record; the two-stage split pass by pass; what the list-template and span-template passes do across fragments; the summary format; the keys; unit modules cloned from several modules; late parsing while compile threads run; start-up from summaries; tier-up; the bundle kept in memory for the run (the input file may be deleted); eviction between reading a summary and parsing its fragment; and the amendments to CGEN_072, CGEN_074, CGEN_081, CGEN_083, CGEN_102 and CGEN_106, and to JITC_001 and JITC_003 (which define the entry kinds and when entries are published; the program items of JITC_005 are the precedent for a new kind), JITC_005 and JITC_006, CGEN_107, CGEN_111, and CGEN_117 (which says no reader parses front-end output any other way than as a whole bundle; parsing single fragments changes that). **Requires the user's ruling reversing M32 (1)**, and a decision on T13. | Review against the E1 audit. No code before this is accepted. |
| **E3** | The split with no reuse: lower per fragment against interface records and run the whole-program stage on summaries, beside the existing whole-module lowering. | Unit IR digests byte-identical, with no tolerated classes: unit modules are already written in canonical order (owned, imports, declarations, each by name), and part 05 makes front-end output identical across solver orders. If the split cannot keep call compaction or helper placement, that is a design change for E2, not an accepted difference. `eco make` output byte-identical. The JIT end-to-end suite, the tier legs, `jit-locality` with unchanged miss counts, `--program-items-check` and `--data-slices-check`, the compiler, the edit corpus. |
| **E4** | Reuse: cached lowered fragments and summaries; fragments parsed on demand; a verify mode that runs the whole-module lowering anyway and compares every summary-decided fact (GC leaf, capacity covered, reachability, split facts, unit plan, stub table, data unit) and every unit digest. | Output and behaviour identical; one warm run against E1; a perturbation test per pass (change something outside a fragment that the pass reads, and require a miss); the JIT cache's tamper tests extended to the new entry kinds; `jit-locality`; the tier legs; the no-edit warm run no slower than E1's figure. |

Ahead-of-time builds (`eco make`) are not a step here: they have no object cache yet.

**D1 is answered: yes (user ruling 2026-12-25).** `eco run` reuses the saved lowering of unchanged fragments and does not lower the whole
program again before `main`. This is stage A of the E2 design: the whole lowered program is still in memory before `main`, and
every whole-program decision is still made from its IR on every run.

**D2 is answered: yes (user ruling 2026-12-25).** The whole-program decisions may come from cached summaries too (stage B), which lifts
M32 (1) in full. Stage A is still built and measured first, since B stands on it. D3 (exit code 125) and D4 (512 MB for the fragments)
were put to the user as what will be done unless they object; neither has been ruled on.

**The verify mode is a switch (user ruling 2026-12-25).** It is on while the cached decisions are being proven, in the gates and in daily
use. Once it has stayed silent long enough to be trusted, it goes off by default, so that an ordinary run does not pay for the
whole-module lowering. It stays available for the gates and for looking into a fault. When it goes off is the user's decision.

## Risks

| # | Risk | How it is settled |
|---|---|---|
| 1 | A pass cannot be split, or its cross-function inputs have no compact summary | E1 and E2. If the local stage cannot be made per-fragment, this part reduces to caching the whole pipeline's output keyed by the bundle, which only helps a rerun with no edit. |
| 2 | A wrong summary decides a trusted fact and corrupts the heap, and nothing checks a summary when it is used | E3's twin; E4's verify mode and perturbation tests; summary entries get the same header checks as object entries |
| 3 | The JIT cache was designed so that a key is a function of the unit's actual IR. The unit-key memo and the summaries weaken that. | The real digest is recomputed on every object miss; the verify mode stays available |
| 4 | The saving is small. The upper bound is about 8 s on the compiler (parse 0.95 s, pipeline 6.81 s, plan 0.49 s), of which the per-function passes are 5.8 s, against an edit-to-`main` time of tens of seconds while the front end dominates. | E1's go/no-go; this part matters only after parts 04 and 05 have cut the front end's time |
| 5 | Front-end units and JIT units do not line up, so one changed function can pull in several fragments | E1 measures it; nothing bounds it (B8d's sole-caller trees and import copies cross home modules) |
| 6 | The user does not reverse ruling M32 (1) | Then this part reduces to what risk 1 describes, which the program cache already delivers |

## E1 as measured (2026-12-24)

**Verdict: go.** After a one-definition edit, `eco run` of the compiler takes 10.9 s to reach `main`.
The proposed path is modelled at 3.3 s, and at 4.9 s with every estimate at its high end.

### The audit

`eco run` (closed world, `build` preset, default switches) runs 22 passes, two of them no-ops
(the GC-free census, on only under `ECO_GCFREE_CENSUS`). The order is `EcoPipeline.cpp`'s; the
passes are in `runtime/src/codegen/Passes/`. Classes: **F** per function, no outside input; **R**
per function, reads outside it; **P** per function for bodies, with module products; **X** changes
other functions; **W** whole-program, summarisable.

| # | Pass | Class | Reads from outside the function | Writes outside the function |
|---|---|---|---|---|
| 1 | DensifyTypeIds | F | the module's type table; none exists with native type descriptors, so it does nothing | none |
| 2 | RCElimination | F | none (it only rejects reference-count operations) | none |
| 3 | EcoPAPSimplify | R | whether the closure target is in the module, and its form; **silently declines** when it is missing | none |
| 4 | EcoCompareCaseRewrite | F | none | declares `Elm_Kernel_Utils_cmp3` |
| 5 | EcoUnconsFusion | F | none | declares `eco_string_uncons_char`, `eco_string_uncons_rest` |
| 6 | UndefinedFunction | R | that every callee has a symbol in the module (check only) | none |
| 7 | JoinpointNormalization | F | none | none |
| 8 | EcoControlFlowToSCF | F | none by default; the equality kernel's declaration only with the `eco.value.eq` string-case path switched off | none by default |
| 9 | EcoListTemplate | X | `eco.list_chunks` on any function of the module; phase 2 needs **every use** of the function in the program | phase 2 rewrites the callee and every caller; declares `eco_scratch_*` |
| 10 | EcoEarlyGcFreeCensus | F | no-op | none |
| 11 | EcoSpanTemplate | P | none for the expansion | creates shared helpers `__eco_list_append_k<kind>`; their content depends on the kind only |
| 12 | EcoFoldProject | R | **the bodies of all `eco.caf_memo` functions**: it erases an unused call to a CAF it finds pure | none |
| 13 | EcoMarkGCLeafCalls | R | `is_kernel` and `eco.gc_leaf` on the callee's declaration (**trusted, not checked**) | none |
| 14 | EcoGCPrepare | F | none | none |
| 15 | SpanToLLVM | R | the GC-leaf stamps and runtime declarations' attributes; alias scopes are made in module order | declares runtime functions |
| 16 | EcoToLLVM | P | list below | list below |
| 17 | EcoListCursor | R | whether `__eco_list_tail_inline` is declared (the same answer per fragment) | declares cursor markers and `eco_list_pos_view` |
| 18 | EcoTailConversions | F | none | none |
| 19 | EcoReachability | W | the symbol graph from `main` and `__eco_init_globals` | erases functions, sets linkage, a module flag |
| 20 | EcoCapHoistPlan | W | the symbol graph, address-taken bits, each function's own allocation facts; whether the equality kernel is declared a GC leaf | attributes on functions, a module flag |
| 21 | EcoGcFreePropagation | W | call edges, each function's first poisoning call, the covered bits of pass 20 | attributes on functions |
| 22 | census report | F | no-op | none |
| after | call compaction (`prepareSplitSource`, `EcoSplit.cpp`) | R | whether each callee is **defined in the module**: a call to a function that is only declared becomes `eco.mcall` | none; then the module is frozen |

`EcoToLLVM` in detail:

- **Module inputs.** `eco.list_chunks` on any function (it changes list head and tail lowering in
  every function, and `main`); the original signature of every closure target (`origFuncTypes`;
  missing gives a fatal error or a wrong declaration); all call-site signatures in the program and
  the smallest capture count over all closure creators, which together decide the saturated entries;
  whether a closure target is *defined* in the module (no entry is made for an external one);
  `eco.caf_memo` on the callee (the caller gets the CAF fast path inline); kernel declaration
  attributes.
- **Module products.** Closure wrappers, saturated entries, evaluator descriptors and layouts,
  string literals and their slots, CAF flags, type descriptor globals, the roots array and its
  count, `__eco_program_info`, `__eco_init_globals`, and the runtime declarations (all are made,
  then the unused ones are erased by a whole-module scan).

**Where the plan's table is wrong or short:**

1. **Fold-project is not "no outside input".** It reads the bodies of CAFs in other fragments. The
   interface record needs one purity bit per CAF, which is itself a fact of the CAF's fragment.
2. **The main pass's bodies are not independent of the program.** The table lists only its module
   products. Its *bodies* depend on `eco.list_chunks` and on the callee's `eco.caf_memo`, and its
   descriptors on all call sites and creators.
3. **Control flow to SCF** reads the equality kernel's declaration only under a non-default switch.
4. **Span lowering's** outside read is the GC-leaf stamps on callees and on runtime declarations.
5. **Call compaction** gives a different result on a fragment for every call to another fragment's
   function. The interface record must say "defined elsewhere", or compaction moves after the
   whole-program stage.
6. The whole-program passes write their facts onto the functions, so a function's lowered hash must
   be taken before passes 19 to 21.

Doc 10 §5's cut still holds: a local stage up to tail conversions, then the whole-program stage.
Its lists lack the CAF purity read, the CAF fast path in callers and the shared append helpers.
Its prerequisites (saturated entries no longer static to the module, the equality leaf pinned, list
templates decided by contract, per-unit global initialisers) are not in the code.

### The timings

Program: the optimized compiler (22,986,736-byte bundle: 575 fragments, of which 536 code, 2
synthetic, 4 hoisted, 32 descriptor pool, 1 link), under `eco-run --optimize` with tiering on, the
guest building `examples/system` `Hello.elm` (the `eco-run-tiering-12` benchmark). Only that guest
was run; time to `main` does not depend on it. `build` preset, private cache and `ECO_HOME`,
serial, one-minute load under 1.0 before each row, three rounds. Every row gave the same guest output. After an edit, the cache is a copy of
the one the unedited program's first run left: objects warm, program cache missed.

Seconds, the three rounds:

| Row | to `main` | whole run |
|---|---|---|
| **(a) no edit, warm: the figure that must not regress** | 0.88, 0.90, 0.89; second warm run 0.83, 0.85, 0.87 | 3.95, 3.95, 4.23; second 3.88, 4.07, 4.01 |
| **(b) after e1** (new function) | **10.93, 10.89, 10.87** | 16.57, 16.71, 17.06 |
| (b) after e3 (one body) | 10.90, 10.90, 10.85 | 16.87, 16.55, 16.93 |
| (b) after e5 (new constructor) | 12.30, 12.42, 12.14 | 18.22, 18.37, 18.25 |
| (c) cold, no cache | 11.90, 11.86, 12.06 | 32.37, 27.88, 27.64 |
| (c) cold, filling the cache | 12.36, 12.22, 12.33 | 30.37, 30.11, 30.24 |

**After a small edit the run reaches `main` only about 1 s sooner than with no cache at all.**
`eco-run-tiering-12` recorded 8.68 s cold and 0.60 s warm for this benchmark; today's rows are
slower, and why was not looked into.

Where the time to `main` goes after an edit (ms, middle of three rounds):

| Part | e1 | e3 | e5 | cold, no cache |
|---|---|---|---|---|
| Read and parse (serial, with the fragment merge) | 648 | 652 | 651 | 646 |
| Verify | 194 | 198 | 197 | 200 |
| **Lowering pipeline** | **7,092** | **7,067** | **7,113** | **7,070** |
| Freeze, call compaction, unit plan | 1,113 | 1,102 | 1,109 | 1,111 |
| Engine creation, of which split facts 460 to 490 | 520 | 526 | 529 | 516 |
| Stub symbols and stub table | 89 | 88 | 90 | 92 |
| Data unit | 1,176 | 1,180 | 2,515 | 2,233 |
| External-name check (a job beside the above) | 469 | 476 | 463 | 476 |

- **Lowering passes after e1 (ms):** EcoToLLVM 2,621 to 2,642; span templates 1,056 to 1,064; tail
  conversions about 1,000; span lowering 505; capacity hoist 447; reachability 280 to 287; list
  cursor about 245; control flow to SCF about 255; GC-free propagation 135; list templates about
  130; PAP simplification 90; GC-leaf marking 88; each other pass under 45. The local stage (passes
  1 to 18) is 6.2 s and the three whole-program passes 0.87 s.
- **Split of the freeze row** (separate run): compaction and freeze 243 ms, unit plan about 810 ms.
- **Data unit:** wall time. e5 changes 6 of 32 data slices, e1 2, e3 none. With no slice missing it
  still costs 1.18 s, against 0.54 to 0.60 s on the no-edit run, because every slice is built and
  digested.
- **Object cache:** of about 12,350 code units linked, e1 compiled 5 (14 functions), e3 1 (1
  function) and e5 1 (1 function), the same in every round, except that e3's second round also
  compiled about 100 units on speculation. The report's 1,500 to 2,200 "miss" lines are
  almost all speculative lookups of units the earlier run never compiled.
- **Unit-module clones and lookups:** summed over the compile threads, about 1.2 s to clone 14,400
  unit modules and 0.4 s of lookups, nearly all after `main` (2 units are needed before it). The
  clone timer is new: row `  unit module clone` of `--report-lowering`, in `EcoLazyEngine.cpp`.
- **Hashing:** 575 fragments, 23 MB: 8 ms on one thread.

### The spread

All 27 corpus edits. Missed units were counted over the *whole* program by digesting every unit
module (83,900 units) of the edited and unedited programs at both fact levels, not only the units
one guest reaches. "Fragments" are those holding a missed unit's members, plus, at tier 1, its
import copies (tier 0 makes none).

| Edit | Fragments changed (KB) | Tier 0: units, functions, fragments | Tier 1: units, copies, fragments |
|---|---|---|---|
| e1 | 2 (111) | 11, 20, 3 | 11, 24, 5 |
| e2 | 2 (110) | 17, 25, 4 | 17, 47, 6 |
| e3 | 1 (12) | 1, 1, 1 | 3, 8, 3 |
| e4 | 5 (189) | 1, 4, 3 | 1, 5, 8 |
| e5 | 3 (198) | 3, 3, 2 | 11, 16, 3 |
| e6 | 3 (207) | 25, 38, 8 | 25, 63, 11 |
| x12-e4 (largest) | 165 (9,521) | 2,891, 3,273, 130 | 2,919, 2,234, 153 |
| x13-e4 | 14 (635) | 184, 249, 21 | 193, 244, 58 |
| x13-e5 | 34 (1,893) | 199, 229, 42 | 202, 452, 59 |
| 11 other edits | 1 to 3 | 1 to 6, 1 to 12, 1 to 7 | 1 to 6, 0 to 2, 1 to 7 |
| 7 other edits | 0 | 0 | 0 |

- **Median edit:** one changed fragment, one missed unit, one fragment to parse.
- One unit draws on at most 7 fragments at tier 0 and 10 at tier 1.
- Unchanged fragments that must be parsed as well: at most 11 at tier 0 (x13-e5), 44 at tier 1
  (x13-e4). Risk 5 is therefore small.
- e5 regenerates 108 front-end units, but only 3 fragments change bytes.
- Functions the back end makes were assigned to the fragment of the function they serve. A few
  saturated entries could not be assigned, so counts for edits with new lambdas may be low by a few.

### The model

Time to `main` after e1 on the proposed path (ms):

| Part | Low | Central | High | Basis |
|---|---|---|---|---|
| Start-up, reading the input | 20 | 20 | 20 | measured |
| Hash all fragments | 8 | 8 | 8 | measured |
| Build and check interface records | 10 | 10 | 100 | **estimate** |
| Load all summaries | 160 | 300 | 800 | **estimate**, see below |
| Lower the changed fragments | 40 | 40 | 40 | measured: 2 fragments, 343 functions, parsed and lowered alone against declarations |
| Reachability, capacity, GC-free | 870 | 870 | 870 | measured on today's IR |
| Unit plan | 810 | 810 | 1,110 | measured on today's IR; high adds compaction and freeze |
| Engine creation with split facts | 520 | 520 | 520 | measured |
| Stub table | 90 | 90 | 90 | measured |
| IR of program-owned functions | 20 | 50 | 200 | **estimate** |
| Data unit | 570 | 570 | 1,170 | measured: the no-edit run's figure (keys from summaries); high is today's figure after an edit |
| **Total** | **3,120** | **3,290** | **4,930** | |
| **Today** | 10,900 | 10,900 | 10,900 | measured |
| **Saving** | **7.8 s, 71 %** | **7.6 s, 70 %** | **6.0 s, 55 %** | |

- **Summary load.** Today's encoded unit plan and base split facts (30.6 MB) decode in 0.16 s on one
  thread. The lowered globals (47,151, 19.5 MB of bytecode) parse in 0.41 s, but only slices that
  miss need them. The high figure loads both and adds 40 %.
- **The whole-program stage is charged at today's cost of walking IR.** On summaries it should be
  cheaper; no credit is taken.
- **Lowering alone.** The changed fragments of e3 take 8 to 13 ms, e5 60 to 69 ms, x13-e5 (34
  fragments) 0.6 s, and x12-e4 (165) 3.3 to 3.5 s. These runs did not have the interface
  record, so they measure cost, not correct output.

### Verdict: go

- **The rule as worded** sets parse plus lowering (7.93 s) against the whole cost of the new path,
  although the plan, facts, stubs and data unit in that cost are paid today too. e1 saves 4.6 s, 43 %
  of time to `main`, centrally, and 3.0 s, 28 %, at the high estimate. Both limits (1 s; a quarter,
  2.7 s) are met.
- **Like for like**, the run after e1 goes from 10.9 s to about 3.3 s (4.9 s at the high estimate).
- **e5** also compiles 6 data slices on either path. Charging it today's full 2.5 s data unit and
  otherwise the central figures, it goes from 12.3 s to about 5.2 s; as worded the saving is 2.7 s,
  22 %, just under the quarter. That shortfall comes from charging the new path for the
  data unit it does not change.
- **Sensitivity.** The three estimates total 0.36 s centrally. As worded, e1 still passes until they
  reach 2.2 s, six times that; like for like, until 5.2 s.
- **In proportion.** With part 05's switches on, the front end takes about 31 s after e1. The whole
  wait from edit to `main` falls from about 42 s to 34 s, or 18 %.

### What this changes in the plan

- **"Why this is hard", additions:**
  - Local lowering reads *bodies* in other fragments (CAF purity, pass 12), not only declarations.
  - List templates phase 2 needs every use of a function in the program, so it cannot stay in the
    local stage as it is. E2 must decide it by contract, or move it.
  - Saturated entries depend on all call sites and closure creators.
  - Call compaction depends on where the callee is defined.
  - An absent interface fact fails silently in passes 3, 12 and 13 and in compaction: the output
    differs, with no error. E4's perturbation tests must cover these four.
- **"Why this is hard", corrections:** the bundle now has 575 fragments and the JIT 83,909 units
  over about 91,900 functions.
- **Risk 1** stays open, narrowed to list templates phase 2 and the saturated entries. **Risk 4** is
  settled by the figures above. **Risk 5** is measured and small.
- **T13 is not needed for `eco run`.** The 11,604 descriptors are all in the pool, with no duplicate,
  and all globals go into the one data unit. It would matter again only if ahead-of-time builds
  compiled fragments separately.
- **What the user must rule on.** Ruling M32 (1) says that parsing, verification and the
  whole-program MLIR pipeline happen up front, for the whole program, before it starts; only the
  LLVM work is lazy. This part would replace that. Before `main`, `eco run` would parse, verify and
  lower only the fragments that changed, take the rest from a cache, and make the whole-program
  decisions from cached summaries. An unchanged fragment would be parsed later, possibly while the
  program runs, and only if one of its functions has to be compiled. The gain is about 7 s to
  `main` after a small edit. The price is that facts the generated code trusts without a check (GC
  leaf, capacity covered) would come from cached summaries, so a bug there could corrupt the heap.
  The question is whether to lift M32 (1) for this purpose. E2 cannot be accepted without a yes.

**Checks:** the tree builds; the JIT end-to-end suite (`check`, unfiltered) passes 4,090 of 4,090;
`jit-locality` passes; `run-eco-run-tests` passes 163 of 163. The only code change is the timer.
