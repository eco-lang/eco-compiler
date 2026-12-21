---
status: partial
updated: 2026-12-21
remaining: "Steps N0 to N5 are implemented in the working tree (snapshot sid-s4), gated and measured, but not committed. N6 (monomorphization keys) is implemented as an experiment behind names.monoKeys (default off, snapshot sid-m1, uncommitted). Open, in order: commit; N7 (positions out of the semantic hashes); N8 (names dump and locality gate); N9 (source-lambda ordinal gap); N10 (closure-kind fallback counter, stale doc comment); N11 last (delete the legacy path one release after the default has shipped). The order-dependent fallbacks listed under Known limits are owned by part 03."
---

# Part 01: stable names (groundwork)

Part of `incremental-front-end-00-master.md`. Design and audit:
`design_docs/incremental-builds/stable-ids/stable-names-design.md`. Invariant: NAME_001.

## Goal

Every symbol and id the front end emits for specs, lambdas, inlined-copy lambdas, tail functions
and type ids is a function of the entity's own key and its owner, except for the cases listed
under Known limits. In-memory dense ids (SpecId, LambdaId, member ids) stay as array handles;
only emitted names change.

The step labels N0 to N5 are this plan's. The invariant NAME_001 and the design document number
the same work S0 to S5, where S3 is lambdas, S4 type keys and S5 closure kinds.

## Why it comes first

With counter names, an edit that adds one reachable function renames most of the program. On the
real compiler source, adding one function with a lambda changed 16,263 function symbols under
counter names and 0 under stable names (4 added). Nothing downstream can be cached until this
holds.

## What was built

| Step | Kind | Before | After | Where |
|---|---|---|---|---|
| N0 | infrastructure | — | `Compiler.Core.StableHash` (portable: only `*`, `+`, remainder below 2^53, so JS, native and JVM hosts agree), `Compiler.IR.Mono.StableNames`, the `names.stable` flag (default on, file-only, cache token `nst=0` when off), `SpecializationRegistry.symbols` | `Config.elm`, `IR/Mono.elm`, `IR/Mono/Registry.elm` |
| N1 | tail and lazy functions | `_tail_<name>_<opId>` | `_tail_<name>$<k>$<enclosing>`, `k` per enclosing function; trailing digits of `mono_inline_N` and `_piN` dropped from `<name>` | `GenerateMlir/Expr.elm`, `Context.elm` |
| N2 | spec symbols | `<Mod>_<name>_$_<specId>` | `<Mod>_<name>_$_<H>`, `H` a 52-bit hash of the global and its final mono type, lambda-set members rendered without counters (source lambdas as holder plus ordinal) | `Monomorphize/Solver/MemberNames.elm`, `IR/Typed/FreeLocals.elm`, `Solver/Engine.elm` (capture-signature parser) |
| N3 | CAF and hoisted specs | counter names | owner's symbol with `_caf` inserted; `<ownerSym>_hoist_<k>` | `MonoOpt/GlobalOptimize.elm`, `MonoOpt/CafHoist.elm` |
| N4 | lambdas, including inlined copies | `<home>_lambda_<uid>` | `<ownerSym>_lambda_<k>`, named by one pass over the final graph at codegen start | `StableNames.lambdaSymbols`, `GenerateMlir/Backend.elm` |
| N5 | type ids | dense, first use | key `2^32 + H(layout key)` in function bodies; a back-end pass `EcoDensifyTypeIds` rewrites keys to dense indices | `GenerateMlir/Context.elm`, `TypeTable.elm`, `runtime/src/codegen/dialect/EcoTypeKeys.cpp` |

Closure kind ids (`_closure_kind`): the front end can emit this attribute on `eco.papCreate`,
but nothing in the back end or runtime reads it, and it does not appear in the self-compile's
output. Members that have a stable member hash now use it as their kind id. Members without one,
and every member under the older substitution engine, still take a run-wide counter (step N10).

## Evidence (2026-12-21)

- **Gates:** Elm tests 23,682 passed; full end-to-end 3,950 + 158 native and 399 JS; `check-jvm`
  244; full bootstrap, including the JS and native fixed points. The bootstrap's native output is
  byte-identical to the stable-name fixed point, so JS-hosted and native-hosted compilers produce
  the same names.
- **Flag off** reproduces the legacy output byte for byte.
- **Census on the self-compile:** 53,168 specs named, 38,340 lambdas, 10,538 type keys; no hash
  collisions, no fallbacks to legacy names.
- **Cost:** +0.92 s on a 59.5 s cold self-compile (medians of five interleaved rounds against
  the pre-change compiler on the same source), +0.8 s of it in monomorphization (spec naming).
  Output +7.1 %. Back-end lowering time unchanged.
- **Locality on the compiler's own source:**

  | Edit | Symbols changed, counter names | Symbols changed, stable names |
  |---|---|---|
  | New top-level function with a lambda | 16,263 removed, 16,267 added | 0 removed, 4 added |
  | Lambda added inside an existing function | 15,724 removed, 15,728 added | 2 removed, 6 added |

## Monomorphization keys (step N6)

Steps N0 to N5 make the names in the *output* stable. Incremental monomorphization (part 05)
also needs stable ids *inside* monomorphization, to tell whether a definition or a spec is the
same as in the last build. They belong with the rest of the identifier groundwork, so they are a
step of this part. Flag `names.monoKeys`, default off, requires `names.stable`, cache token
`nmk=1`. Invariant NAME_002 (experimental). Nothing is stored or reused by this step.

| Id | Today | Stable form built | Why not the obvious form |
|---|---|---|---|
| Type-variable, source-lambda and arrow ids | one supply over the merged program | a complete **body hash** per definition (per cycle; links followed), with these ids replaced by their order of first appearance | Renumbering the graph is unsafe: type-variable ids are shared across a module's definitions through the solver, and source-lambda ids share an integer space with member ids |
| Local-name counters (`_eta`, `_kv`, `_pi`; `$ka` in records) | run-wide | per definition; `$ka` normalised when hashing | — |
| SpecIds | run-order integers | a **filing key**: the global plus the type the registry files the spec under, known when the spec is created | The spec hash of step N2 uses the final type, known only after the loop |
| Lambda ids | run-order integers | (owning item, ordinal in a pre-order walk of the item's node) | The lambda names of step N4 are assigned at code generation |
| Member and family ids | run-order integers | a structural **member key** tree: holder plus ordinal for source lambdas, capture signature with nested members | The member tokens of step N2 are one-way hashes |
| — | — | per item, at item end: a **record hash** of its node with every id in the forms above, and the list of specs it references | This is what a cache compares to detect change |

Where: `Compiler/IR/Typed/BodyHash.elm`, `Compiler/Monomorphize/Solver/MonoKeys.elm`,
`StableHash.Wide`, hooks in `Solver/Engine.elm` and `Solver/Monomorphize.elm`, per-definition
counters in `PreMono/{EtaExpand,TypedKernelValues,InlineSimplify}.elm`.

**Evidence (2026-12-21).** Cold self-compile, five interleaved rounds, one compiler binary:

| Arm | Wall (median) | Monomorphization | Peak memory |
|---|---|---|---|
| Off | 59.08 s | 23.4 s | 7.68 GB |
| On | 61.37 s | 25.9 s | 7.85 GB |

- Added monomorphization time: body hashes 0.6 s, member keys 0.2 s, record hashes 1.7 s.
- Output is byte-identical with the flag on and off. The JS-hosted and native compilers give
  the same keys. 14,504 definitions, 54,206 specs and 76,405 members keyed; no collisions, no
  fallbacks.
- Stability on the compiler's own source: a new function with a lambda changes 1 body hash and
  2 record hashes and adds 4 specs. A lambda added inside a function changes 1 body hash and 2
  record hashes, adds 6 specs and removes 3 (the sibling-ordinal shift of step N9).
- Elm tests (23,874) and the full end-to-end gate pass with the flag at its default (off). The
  bootstrap was not run.

**Open in this step:**
- A cycle among members is written as a marker giving the distance up the tree, which depends
  on where the cycle is entered. None occurs on the self-compile; part 03 step B6 guards it.
- NAME_001 clause 4 in `design_docs/invariants.csv` still says closure kinds never use a
  counter; correct it with step N10.
- The filing key and the item ordinal are second identities beside the names of steps N2 and
  N4. Part 05 step M4 must revisit this and either unify them or justify keeping both.
- Source positions are in the body and record hashes, so an edit above a definition in the same
  file changes its hash: step N7.
- The record of a re-translated spec (one on the self-compile) depends on the run's history.
- The record walk is unoptimised; it is most of the cost.
- Sibling-lambda ordinals: step N9.
- The pre-mono inliner is off by default, so the `_pi` counter does not occur on the
  self-compile and its per-definition form is tested only on small programs.

## Follow-ups

| Step | What | Why | Check |
|---|---|---|---|
| N7 | Key on a **semantic hash** that leaves every source position out. No source position reaches MLIR output today: the native `Debug.todo` takes only its message, Elm has no run-time match failures, and code generation emits unknown locations throughout; only the JS back end uses positions, and its output is not cached. Step N6 already computes a position-free body hash for its dump; make it the key, do the same for record hashes, and fix the `BodyHash.elm` comment that says otherwise. Add a test that fails if a position ever reaches MLIR. | An edit above a definition must not change its key (the master plan's cache design: separate what a result means from where it was written). Needed before part 05 builds on the keys; part 04 does not use these hashes. N6's stability evidence came from edits at the end of a file, where no position moved, so this case is untested. | Insert a comment line at the top of a module: no key in that module changes |
| N8 | A names dump (`names.dump=<file>`: kind, key, owner, name per minted entity) and a locality script over the X1/X12/X13 edit sets | The R4 gate: a name may change only if its owner's input changed. Part 04's slices dump (G4) extends it. | 0 moved names except the documented gaps |
| N9 | Source-lambda identity finer than (holder, ordinal) | Adding a lambda to a function shifts that function's later lambda ordinals; those ordinals are in the keys of instances that take the lambdas as arguments, so those instances are renamed (the "2 removed" above). Options: ordinal within the enclosing let or argument position; or a hash of the lambda's own body plus a disambiguating ordinal among equal bodies. | The second edit above shows 0 removed |
| N10 | Closure kind ids without a counter: give members that lack a stable hash a hash of their holder token instead. Also fix the `NamesConfig` doc comment in `Config.elm`, which still says stable names cover only tail and lazy functions. | The last run-order value that can reach emitted text from this part | A hand-built graph: permuting node order leaves every `_closure_kind` unchanged |
| N11 | Delete the legacy naming path and the flag. Do this last, and before part 02 step T12. | One release after the default has shipped | Bootstrap; flag removed from `Config.hash` |

## Known limits, handled in later parts

- Emission order is still SpecId order (part 04, C1).
- Function-local names (`mono_cse_N`, `mono_inline_N`, `$ka<N>`, `_kv<N>`, `_eta<N>`, `_pi<N>`)
  are numbered over the whole pass (part 03, step B2). With `names.monoKeys` on, step N6
  already numbers `_eta`, `_kv` and `_pi` per definition.
- The type table itself is positional (part 02).
- `CafHoist` hoist names carry an owner and an ordinal that can move (part 03, step B5).
- Three fallbacks still depend on order and are guarded only by counters that read 0 on the
  self-compile: the `_<j>` suffix when two spec symbols clash, tokens for members of a member
  cycle, and upward probing of type keys when descriptors are off (part 03, step B6).
- Legacy names remain as a fallback for hand-built test graphs and whenever `names.stable` is
  off; the cache of part 04 is disabled in that mode.
- The hashed-worker template is built from the first call site found (part 03, step B4).

## Records

Snapshots `sid-base` (before) and `sid-s4` (after) under `snapshots/lss-loop/`. Patches and
timing logs from the implementation session were kept in `/tmp/stable-ids/` and are not durable;
the numbers above are the record.
