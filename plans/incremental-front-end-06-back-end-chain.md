---
status: not-started
updated: 2026-12-22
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

## Risks

| # | Risk | How it is settled |
|---|---|---|
| 1 | A pass cannot be split, or its cross-function inputs have no compact summary | E1 and E2. If the local stage cannot be made per-fragment, this part reduces to caching the whole pipeline's output keyed by the bundle, which only helps a rerun with no edit. |
| 2 | A wrong summary decides a trusted fact and corrupts the heap, and nothing checks a summary when it is used | E3's twin; E4's verify mode and perturbation tests; summary entries get the same header checks as object entries |
| 3 | The JIT cache was designed so that a key is a function of the unit's actual IR. The unit-key memo and the summaries weaken that. | The real digest is recomputed on every object miss; the verify mode stays available |
| 4 | The saving is small. The upper bound is about 8 s on the compiler (parse 0.95 s, pipeline 6.81 s, plan 0.49 s), of which the per-function passes are 5.8 s, against an edit-to-`main` time of tens of seconds while the front end dominates. | E1's go/no-go; this part matters only after parts 04 and 05 have cut the front end's time |
| 5 | Front-end units and JIT units do not line up, so one changed function can pull in several fragments | E1 measures it; nothing bounds it (B8d's sole-caller trees and import copies cross home modules) |
| 6 | The user does not reverse ruling M32 (1) | Then this part reduces to what risk 1 describes, which the program cache already delivers |
