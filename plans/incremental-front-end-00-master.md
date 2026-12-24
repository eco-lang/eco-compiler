---
status: partial
updated: 2026-12-22
remaining: "Parts 01 and 02 are implemented in the working tree (snapshots sid-s4, sid-t3 and sid-m1, uncommitted); their follow-ups are listed in each part. Parts 03 to 06 are not started."
---

# Incremental front end: master plan

**Aim.** Make the compiler front end incremental all the way up to the eco MLIR dialect: after a
source edit, the front end redoes work only for the code the edit really affects, and writes
output that is byte-identical to a clean build.

**How.** Three things have to be true, in this order:
1. **Stable identities.** Every name and id in the output depends only on the entity it names,
   never on discovery order. Without this, one edit renames thousands of unrelated functions and
   nothing can be reused.
2. **No positional program-wide artifacts and no order-dependent choices.** A table indexed by
   position, a counter over the whole module, or a "first one wins" election makes unrelated
   output change even when names are stable.
3. **A cache keyed by real inputs.** The output is split into units. A unit is regenerated only
   when its inputs changed, and the final output is assembled from cached and fresh units.

## The parts

| Part | File | What | State |
|---|---|---|---|
| 01 | `incremental-front-end-01-stable-names.md` | Stable names for specs, lambdas, inlined-copy lambdas, tail functions and type keys; stable keys inside monomorphization (definitions, specs, lambdas, members) | implemented, uncommitted; the monomorphization keys are an experiment behind a flag |
| 02 | `incremental-front-end-02-type-descriptors.md` | Runtime type info as per-type descriptors instead of one positional table | implemented behind a flag, uncommitted |
| 03 | `incremental-front-end-03-order-free-output.md` | The remaining blockers: string-literal numbering, JIT unit and data-slice cutting, order-dependent elections, local-name counters | not started |
| 04 | `incremental-front-end-04-mlir-fragment-cache.md` | The output becomes per-unit MLIR fragments in a cache, assembled into a bundle; unchanged units skip code generation | C0 to C3 done 2026-12-22, uncommitted (units and canonical order; the bundle is the default output; slices and the edit corpus, no reuse yet; slice cost over D5's threshold, to decide); C4 to C7 not started |
| 05 | `incremental-front-end-05-skip-global-phase.md` | Unchanged units also skip monomorphization's per-spec work and the passes after it, using small per-spec records and summaries beside the fragments; no monomorphized code is stored | step M-1 (the monomorphization result no longer depends on work order; MONO_039, MONO_040) done 2026-12-22; measurement and a prototype are ready to build, the rest needs a design, with a buildable fallback |
| 06 | `incremental-front-end-06-back-end-chain.md` | The back end runs its per-function lowering only for changed fragments, by splitting the lowering into a per-fragment stage and a whole-program stage on summaries | not started; a research stage |

Each part lists its own steps, gates and open decisions. Later parts depend on earlier ones:
- 04 needs 01 (including its names dump, step N8, for the locality gate; not N6 or N7), 02 up to and including
  descriptors on by default (step T11), and 03 steps B1 to B6. 03 steps B8a to B8c must land
  before 04's step C1, which changes module order.
- 05 needs 04, and 01's monomorphization keys (steps N6 and N7).
- 06 needs 04, 03 steps B7 and B8a to B8d, and 02's native type descriptors with step T13.

**Terms used throughout.**
- **Spec:** one specialization of a definition at concrete types, the unit monomorphization
  produces. **SpecId:** its in-memory index, assigned in discovery order.
- **Self-compile:** the compiler compiling its own source, the benchmark workload.
- **X1, X12, X13 edit sets:** fixed lists of small source edits to the compiler's own source,
  used to measure how much output an edit changes. They are defined in
  `design_docs/incremental-builds/exp-x1-blast-radius.md` and `exp-x13-fact-db.md`, with scripts
  under `design_docs/incremental-builds/experiments/`. "The X13 model" is the source-level model
  in `exp-x13-fact-db.md`, which predicted 0 to 14 dirty units of 312 per edit with stable names.
- **Stamp:** a hash of the compiler build and its configuration; every cache key includes it.

## The cache design: one chain of hashes

The caches of this plan, and the JIT's existing object cache, follow one design: a Merkle DAG.
Every artifact is identified by a hash of its content and of the things it refers to, so one
hash stands for a whole subgraph, equal subgraphs have equal hashes, and comparing two builds
skips every branch whose hash matches. This section states the design. An earlier document,
`design_docs/incremental-builds/10-thin-link-design.md`, already works out per-unit summaries and
whole-program solves on them; parts 05 and 06 build on it.

- **Two hashes per step.** An **action key** identifies a computation: the step, its version,
  its settings and the content hashes of its inputs. A **content hash** identifies its result.
  The next step takes the content hash as its input, never the previous action key. So when a
  step is rerun and produces the same result, everything after it is reused (early cutoff).
- **Two maps.** An **action cache** maps action key to content hash. A **content store** maps
  content hash to bytes. Deciding what to rebuild walks the action cache; bytes are read only
  when something consumes them.
- **No invalidation.** A changed input gives a different key; old entries stay valid for their
  inputs. Eviction is separate from correctness.
- **Bytes are read only when consumed**, with one exception: the bundle writer copies every
  fragment (about 18 MB) on every build.
- **Where the rule is not yet met.** Part 04 keys a unit on a hash of what its specs' code
  generation reads, which is a hash of inputs. So a rerun of the global phase that changes an
  input without changing the generated code still regenerates the unit; the cutoff comes one
  step later, at the fragment's own hash.
- **Each consumer keys on what it reads.** A step takes the hashes of the definitions and
  whole-program decisions it uses, never a hash of the whole program.
- **Meaning apart from position.** Source positions are hashed separately from semantic content
  (part 01 step N7).
- **The key must name every input.** The design gives no protection against a missing one; the
  verify modes and perturbation gates of each part do.

**Why two hashes.** Suppose a comment in a module is edited. If each step's key were derived
from the previous step's key, the changed source hash would change the parser's key, then the
type checker's, and so on to machine code: everything reruns. With a content hash between
steps, the parser reruns, produces the same semantic tree (comments and positions are not part
of it), and every later step finds its inputs unchanged. The same cutoff applies at every step.

**What a Merkle DAG does not do.** It identifies and shares data, and it answers "have I done
exactly this computation before". It does not make a computation incremental: the grain of the
cache is the grain of the computations. One function over the whole program can only be reused
whole. Hence the order of this plan:
1. First stop whole-program phases from invalidating what follows them. Even if the global
   phase reruns in full, most definitions come out with the same content hash, and per-unit
   work after it is reused. This is part 04.
2. Then make the whole-program phases themselves incremental, which needs a third thing beside
   the content store and the action cache: recording which inputs each computation actually
   read, because for monomorphization they are not known before it runs. This is part 05.

**Several fingerprints per thing.** Different consumers depend on different aspects of the same
definition or module, and each should key only on the aspect it reads:

| Aspect | Changes when | Who keys on it |
|---|---|---|
| Exported interface (types) | a signature changes | type checking of importers |
| Implementation | a body changes | anything that copies the body (inlining) |
| Calling convention and symbol | arity, representation or name changes | callers that emit a plain call |
| Optimization summary | a fact a whole-program pass reads changes | that pass |
| Positions | text moves | diagnostics and source maps only |

**Cycles.** A hash cannot depend on itself, so mutually recursive definitions cannot each hash
the other. Stored IR refers to other definitions by stable symbolic name, with dependencies
tracked beside it; a recursive group is hashed as one unit only where an analysis must process
the group together.

**What makes hashes unstable, and where the plan deals with it.**

| Source of instability | Dealt with in |
|---|---|
| Ids allocated across the whole program | part 01 (names, monomorphization keys) |
| Type-variable and local numbering | part 01 N6 (normalised when hashing); part 03 B2 |
| Back-end numbering: string globals, JIT unit and slice cutting, type ranks | part 03 B7 and B8; part 02 |
| Generated function names | part 01 N2 to N4 |
| Dictionary traversal and discovery order | part 03 (elections); part 04 (canonical order) |
| Source positions | part 01 N7 |
| Absolute paths, timestamps | part 04 (bundle header and stamp) |
| Parallel or order-dependent assembly | part 04 (order-free merge) |
| Compiler and format changes | the stamp: build id, config hash, format version |

**Storage grain is not cache grain.** Functions are fingerprinted individually but stored
packed, a unit per fragment, so the cache does not become hundreds of thousands of small files.

**Prior art this follows.** Git (immutable content-addressed objects); Bazel (action cache
separate from content store); rustc's incremental compilation (recorded query dependencies,
stable fingerprints, early cutoff); LLVM ThinLTO (a light whole-program analysis on summaries,
then per-unit back-end work reused by its own content, imports and the global decisions it
consumes). ThinLTO is the closest to what parts 05 and 06 do.

The chain, end to end:

| Step | Action key built from | Content |
|---|---|---|
| Per definition (part 01 N6, N7) | recomputed every build from the typed graph, at the start of monomorphization | semantic body hash |
| Per spec (part 05) | translation: the hashes of what it read. After it: one combined slice over the whole-program verdicts on everything its item-end node mentions | its records: effects, and its contributions to the whole-program decisions |
| Per unit (part 04) | for each of its specs, a hash of everything that spec's code generation reads | an MLIR fragment, identified by the hash of its bytes |
| Per fragment, back end (part 06) | the hash of the fragment's bytes (recomputed by the back end), its interface record, the JIT's engine key | the lowered fragment and its summary for the back end's whole-program stage |
| Per JIT unit (part 06) | the back end's hashes of its members' and import copies' lowered IR, its declarations, the whole-program facts and module flags they use, the lowering request, the engine key | the unit's IR digest, which is the key of its object in the JIT's existing cache |

The front end and the back end share the chain and the discipline, not code or one directory:
the front end is Elm with its own store under `eco-stuff`, and the JIT keeps its own hardened
object cache. That cache is one map from a digest of a unit's printed IR to its object, so it
is keyed by content but has no separate action cache today. The only front-end hash the back end relies on
is the hash of a fragment's bytes, which it recomputes itself.

## What the output looks like before and after

| | Today | After part 04 |
|---|---|---|
| Front-end output | one `.mlir` bytecode file, whole program | one **bundle** file: an index plus one bytecode fragment per unit |
| Units | none | 594 on the self-compile: home modules split into hash buckets of at most about 290 specs, plus a small link unit |
| Cache | none after type checking | `eco-stuff/<ver>/mlir-cache/<stamp>/`: fragments by content hash, key records by unit key, a manifest per entry point |
| On an edit | every function is regenerated and re-encoded | only the units whose inputs changed (the X13 model predicts 0 to 14 of 312 module units; part 04 measures its own baseline) |
| Back end input | one module | the same single module, spliced from the bundle by a shared loader |

## What each part buys, on the cold self-compile (about 61 s wall, front end only)

"After 05" describes part 05's preferred route (small records per spec, no stored nodes). The
time in its last row is the fallback route's (nodes stored), the only one with an estimate; how
the preferred route compares is unknown until part 05's design step. Neither figure includes the cost of computing the
monomorphization keys themselves, measured at +2.3 s per build and not yet optimised.

| Phase | Time today | After 04 | After 05 |
|---|---|---|---|
| Parse, check, build (already incremental per module) | 20.3 s cold, 0.05 s warm | same | same |
| Graph load, id assignment, pre-mono passes | about 3.8 s | every build | every build |
| Monomorphization | 24.4 s | every build | dirty specs translated; the rest replayed from records |
| Representation, inlining, global optimizer | 3.4 s | every build | the whole-program decisions on stored contributions; rewrites only for rebuilt specs (preferred route) |
| MLIR code generation and encoding | 8.8 s (9.3 s with descriptors on) | dirty units only, plus whole-program tables | same |
| **One-function edit, warm** | **about 41 s** | **about 33 to 35 s (estimate)** | **about 18 to 25 s (estimate)** |

The phase times are medians of five cold runs with today's defaults (stable names on,
descriptors off). The 3.8 s row is the gap between the timed phases and wall time in one run; it
has no timer of its own. The "about 41 s" is the same build with parse, check and build warm.
The numbers in the last row are estimates from reading the code, not measurements. Part 04 step
C0 and part 05 step M0 exist to replace them with measurements before the expensive work starts.

## Rules that hold across all parts

- **Clean equals incremental.** An incremental build's output must be byte-identical to a clean
  build's. Every part has a gate for this. It is also what the bootstrap fixed point needs.
- **Identity never comes from order.** No new counter over the whole run, no "first seen wins".
  A hash clash is an error, never a probe or a suffix, because a probe depends on order. Three
  paths built in part 01 still break this rule: the suffix added when two spec symbols clash, the
  upward probing of type keys when descriptors are off, and the tokens given to members of a
  member cycle. None fires on the self-compile. Part 03 step B6 turns each into a hard failure.
- **A verify mode for every cache.** Each cache layer has a mode that recomputes every hit and
  compares. A missing key component then shows up as a mismatch in testing, not as a silent
  miscompile.
- **Timing per stage is light; careful timing comes at the end.** To check a stage, run the
  self-compile once cold and once warm (the same build again with nothing changed, and from
  part 04 on also once after a one-function edit), on an unloaded machine, and read the wall
  time and the per-phase lines of `--stats`. One run varies by roughly half a second to a
  second, so it can show a regression or a saving of a few seconds, not a few tenths. A
  go/no-go that turns on a smaller difference is decided on the per-phase timers, or deferred.
  Interleaved multi-round timing, memory, startup and binary-size measurements are done once,
  after the last part that is built, and wherever a single run leaves a decision unclear.
- **Measure before building.** Each cache stage starts with timers and a "would it hit" dump,
  and has a stated go/no-go threshold.
- **Flags.** `names.stable` (on by default), `names.monoKeys` (off by default) and
  `names.typeDescs` (off by default, to be turned on in part 02's follow-ups) gate parts 01 and 02. The fragment cache gets its own setting and
  is opt-in until its gates have been green for a release.

## Supporting material

Research and audits behind this plan, copied into the repo so the plan does not cite `/tmp`:

| File under `design_docs/incremental-builds/stable-ids/` | Content |
|---|---|
| `stable-names-design.md` | Design and code audit for part 01 |
| `type-descriptors-design.md` | Audit of type-id assumptions and the descriptor design for part 02 |
| `blockers-audit.md` | Code-reading audit of what still blocks incremental builds after parts 01 and 02 |
| `blockers-research.md` | The three blockers of part 03 in depth, with experiments, plus an 18-row sweep of order-dependent choices |
| `frontend-cache-research.md` | The unit, slice, layout and assembly design for part 04, and the staged path for part 05 |
| `measurements.md` | Cost and locality measurements of type descriptors, and the experiments confirming two blockers |
| `mono-type-variable-ids-and-taint.md` | Where type-variable ids come from, what the taint table is, and a stable key for it (part 05) |
| `unit-sizes-and-dirty-units.md` | Measured unit sizes under several unit rules, and specs rebuilt per edit (parts 04 and 05) |
| `post-mono-stages-groundwork.md` and `post-mono-stages-A` to `-D` | Every step between monomorphization and code generation, and the groundwork for part 05's design step |

Earlier background: `design_docs/incremental-builds/` docs 01 to 11 and the X1 to X13 experiment
write-ups. Several statements there are out of date after parts 01 and 02;
`frontend-cache-research.md` §1.2 lists them.

## Out of scope

- **An ahead-of-time object cache.** The JIT has an object cache, and parts 04 and 06 chain it to
  the front end. Caching objects for `eco make` executables is a separate plan (doc 10 stage 1).
- **A long-running compiler server.** Part 05 treats it as an alternative to an on-disk codec and
  does not depend on it.
- **Skipping all global-phase work for unchanged code.** After part 05, unchanged code still
  pays for graph load and the pre-mono passes, hashing, record validation and replay, the
  whole-program steps, and a full rebuild of every spec in a changed unit.
- **JVM per-class stability.** JVM output is one jar with no unit caching today.
