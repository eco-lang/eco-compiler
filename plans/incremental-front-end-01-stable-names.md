---
status: partial
updated: 2026-12-22
remaining: "Steps N0 to N10 are implemented in the working tree, but not committed. Snapshots: sid-s4 (N0 to N5); sid-m1 (N6, behind names.monoKeys, default off); p01-n10 (N7, N10); p01-n9 (N8, N9). Bootstrap passed with N7 to N10 on 2026-12-22 (run after part 02 T11). Open: commit; N11 last (delete the legacy path one release after the default has shipped). The same-scope lambda shift of N9 (fixture e6) and the order-dependent fallbacks listed under Known limits remain; part 03 owns the fallbacks."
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
but nothing sets the closure-side kind it is emitted from, so it does not appear in the
self-compile's output, and nothing in the back ends or runtime reads it. Since step N10 every
stamped kind is a stable hash (member key, or holder token for an un-interned source lambda); the
run-wide counter is left only for `names.stable` off.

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
- ~~NAME_001 clause 4 still says closure kinds never use a counter~~: corrected by step N10.
- The filing key and the item ordinal are second identities beside the names of steps N2 and
  N4. Part 05 step M4 must revisit this and either unify them or justify keeping both.
- ~~Source positions are in the body and record hashes~~: removed by step N7 (below).
- The record of a re-translated spec (one on the self-compile) depends on the run's history.
- The record walk is unoptimised; it is most of the cost.
- Sibling-lambda ordinals: step N9.
- The pre-mono inliner is off by default, so the `_pi` counter does not occur on the
  self-compile and its per-definition form is tested only on small programs.

## Follow-ups

| Step | What | Why | Check |
|---|---|---|---|
| N7 | **Done 2026-12-21** (see "Steps N7 and N10" below). Key on a **semantic hash** that leaves every source position out. No source position reaches MLIR output today: the native `Debug.todo` takes only its message, Elm has no run-time match failures, and code generation emits unknown locations throughout; only the JS back end uses positions, and its output is not cached. Step N6 already computes a position-free body hash for its dump; make it the key, do the same for record hashes, and fix the `BodyHash.elm` comment that says otherwise. Add a test that fails if a position ever reaches MLIR. | An edit above a definition must not change its key (the master plan's cache design: separate what a result means from where it was written). Needed before part 05 builds on the keys; part 04 does not use these hashes. N6's stability evidence came from edits at the end of a file, where no position moved, so this case is untested. | Insert a comment line at the top of a module: no key in that module changes |
| N8 | **Done 2026-12-22** (see "Steps N8 and N9" below). A names dump (`names.dump=<file>`: kind, key, owner, name per minted entity) and a locality script over the X1/X12/X13 edit sets | The R4 gate: a name may change only if its owner's input changed. Part 04's slices dump (G4) extends it. | 0 moved names except the documented gaps |
| N9 | **Done 2026-12-22** (see "Steps N8 and N9" below). Source-lambda identity finer than (holder, ordinal) | Adding a lambda to a function shifts that function's later lambda ordinals; those ordinals are in the keys of instances that take the lambdas as arguments, so those instances are renamed (the "2 removed" above). Options: ordinal within the enclosing let or argument position; or a hash of the lambda's own body plus a disambiguating ordinal among equal bodies. | The second edit above shows 0 removed |
| N10 | **Done 2026-12-21** (see "Steps N7 and N10" below). Closure kind ids without a counter: give members that lack a stable hash a hash of their holder token instead. Also fix the `NamesConfig` doc comment in `Config.elm`, which still says stable names cover only tail and lazy functions. | The last run-order value that can reach emitted text from this part | A hand-built graph: permuting node order leaves every `_closure_kind` unchanged |
| N11 | Delete the legacy naming path and the flag. Do this last, and before part 02 step T12. | One release after the default has shipped | Bootstrap; flag removed from `Config.hash` |

## Steps N7 and N10 (done 2026-12-21)

Snapshots `p01-n7-base` (before) and `p01-n10` (after), uncommitted.

**N7, positions out of the keys.** `BodyHash` hashes no region and no `Located` position, and
the item records of `MonoKeys` hash no region. One walk still gives a separate position hash, kept
only when the dump is asked for, as the dump's diagnostic column (`def name hash positions`).
The plan's claim holds. Regions in Mono nodes are only carried; `Debug.todo` and `Debug.log`
take only their message; every MLIR op has an unknown location; and `Cse`, `CafHoist` and
`CafDedupe` zero regions before they compare expressions. Positions reach only compile-time error
messages, the inliner report and the JS back end. Tests: `PositionFreeMlirTest` (a program and
the same program with every position moved, in row and column, give identical MLIR) and
MonoKeysTest "keys ignore source positions".

Probe on the compiler's own source (a scratch copy): a comment and a blank line were inserted above the
imports of `Compiler.Parse.Expression` (65 definitions in the dump, 17 of them not links). The
result: 0 body hashes, 0 filing keys and 0 record hashes changed, and the 16 position hashes that
moved are all in that module. The edited source's MLIR is byte-identical to the unedited one.

**N10, closure kinds.** `MemberNames.nameSpecs` adds to `lssMemberHashes` the hash of the
holder token `L<holder>` of every source lambda that is not an interned member id.
`AbiCloning.kindIdFor` reads only that table. It crashes on two members with one kind (no
probing). It also crashes on a member missing from a non-empty table. The counter is left
only for an empty table (`names.stable` off, hand-built test graphs). The substitution engine
puts no member in a lambda set, so nothing of it is stamped, and it needs no counter. The kinds
reach no output: `_closure_kind` comes from `ClosureInfo.closureKind`, which nothing sets. The
stamps go to `CallInfo.closureKind`, read only by AbiCloning's fingerprint, by equality. The
self-compile has no `_closure_kind` attribute (checked on the text form of sid-t3). Test:
`AbiCloningKindIdTest` (swapping two nodes leaves every kind unchanged with the table seeded, and
swaps them under the legacy counter; holder hashes do not depend on the lambda's id).
NAME_001 clause 4, NAME_002 and CGEN_CLOSURE_006 are amended. The `NamesConfig` doc comment is
fixed.

**Checks.** The output with defaults and with `names.monoKeys` on is byte-identical to
`sid-t3.mlir`. N10 changed no output. Two flag-on dumps are identical. Cold self-compile, single
runs: off 58.92 s (monomorphization 23.2 s, 7.66 GB); on 61.67 s (25.9 s, 7.82 GB): +2.75 s.
That is within single-run noise of N6's +2.3 s median, so dropping positions did not measurably
change the cost. Gates: Elm tests 918 + 22,961 passed, 0 failed; `full` exited 0 (3,968 + 158 E2E, 399 JS, eco-run 125 cases, "OK: 0 failure(s)"). Bootstrap not run.

**Bootstrap (2026-12-22).** The end-of-part bootstrap covering parts 01 and 02 ran after part 02
step T11 (snapshot `p02-t11`, which holds N7 to N10 and `names.typeDescs` on by default):
`cmake --build build --target bootstrap` exited 0, with the JS and native fixed points
(`/tmp/stable-ids/logs/t8-t11-bootstrap.txt`). So the bootstrap passed with N7 to N10.

## Steps N8 and N9 (done 2026-12-22)

Snapshots `p01-n8-base` (before, equal to `p01-n10`), `p01-n8` (after N8) and `p01-n9` (after
N9), uncommitted. Diffs are in `/tmp/stable-ids/patches/` (not durable).

**N8, names dump.** `names.dump=<file>` is file-only, with no `Config.hash` token. It writes one
sorted, tab-separated line per minted emitted entity: kind, key, owner, name. The kinds are
`spec`, `caf`, `hoist`, `legacy`, `lambda`, `tail`, `lazy` and `typekey`, plus `srclambda` (the
holder token of every source lambda). Each spec line also carries `shape=` and `in=`: its key with
holder tokens erased, and the source-lambda tokens in its key. Code: `MemberNames.dumpRows`, the new
`Compiler.GenerateMlir.NamesDump`, and `writeNamesDump` in `Builder.Generate`. With the dump and
`names.monoKeys` on, the self-compile's MLIR is byte-identical to `sid-t3.mlir`. The dump has
108,474 rows: 41,709 spec, 38,441 lambda, 15,753 srclambda, 10,549 typekey, 1,594 tail, 256
hoist, 172 caf, 0 lazy.

**N8, locality gate.** `design_docs/incremental-builds/experiments/names-locality/locality.py`
builds a base compiler source tree and each fixture cold, with the dump and the monoKeys dump. It
reports names removed, added and moved by owner. A removed name is not counted as moved when it
is explained (its own definition changed), follows its owner (a lambda of a renamed spec), is
dropped (its owner is gone) or is a gap listed in `gaps.tsv` (each gap names its plan item). Any
other removed name is moved, and fails the gate. Fixtures, as patches against `compiler/src`:

- e1: the monokeys probe e1 (a new function with a lambda).
- e2: the monokeys probe e2 (a lambda added beside siblings).
- e3: a body edit.
- e4: a new call to a library generic at a new type.
- e5: a new constructor.
- e6: a lambda added before a sibling in the same scope (added in N9; it shows the remaining gap).

The script also takes the X13 edits as `x13:eN` (all 11 apply to the base; e4 uses `Debug.log`)
and the X12 edits as `x12:eN`. Of the X12 edits only e1 and e7 still apply: e2 to e6 and e8 to e10
use old module paths, and e8 has a hunk that fails. The X1 set is the same as X12's. None of the
X edits was run in this step.

Results (removed / added / moved; monoKeys filing keys appeared / disappeared):

| Fixture | Before N9 (`eco-n8`) | Shape variant, rejected | After N9 |
|---|---|---|---|
| e1 | 0 / 8 / 0; 4 / 0 | 1 / 9 / 0; 4 / 0 | 0 / 8 / 0; 4 / 0 |
| e2 | **3 / 9 / 1, FAIL**; 6 / 3 | **4 / 10 / 1, FAIL**; 6 / 3 | 0 / 6 / 0; 3 / 0 |
| e3 | 0 / 0 / 0; 0 / 0 | 48 / 48 / 0; 18 / 18 | 0 / 0 / 0; 0 / 0 |
| e4 | 0 / 8 / 0; 5 / 0 | 1 / 9 / 0; 5 / 0 | 0 / 8 / 0; 5 / 0 |
| e5 | 0 / 1 / 0; 1 / 0 | 3 / 4 / 0; 1 / 0 | 0 / 1 / 0; 1 / 0 |
| e6 | not run | not run | 7 / 12 / 0, 2 gap; 5 / 2 |

Before N9, e2 moved `Array_indexedMap_$_…` because its key held `Prune.rebuild#<ordinal>`. The 3
filing keys that disappeared were Array.indexedMap, Elm.JsArray.foldl and Elm.JsArray.indexedMap.

**N9, options.**

- (a) Structural path. A path through the typed tree moves whenever earlier code in the holder
  changes shape. The `_vN` renumbering and the reshaping of decision trees move it even when the
  source edit is elsewhere.
- (b) Body hash, with an ordinal only among equal hashes. This was built and measured (the middle
  column; the binary was `eco-n9-shape`), and rejected. A copy of a sibling lambda, as in e2, is
  an equal hash, so it still shifts its twin: e2 still fails. Every body edit renames the lambda,
  every lambda around it, and every spec that takes one: e3 renamed 18 specs and 28 lambdas. It
  also needed alpha-invariance and the stripping of generated-name counters to be stable at all.
- (c) Enclosing binding plus an ordinal. **Chosen**, without the hash of (b).

The identity is `<holder>#<path>:<k>`. `<path>` is the names of the `let` definitions (values,
functions and tail functions) whose bound expression or loop body encloses the lambda, outermost
first, joined by `/`. Compiler-generated names (a leading `_`) are skipped, so a destructuring
`let` adds no step. `<k>` is the lambda's position among the holder's lambdas with the same path,
in pre-order. Names are stable across body edits (e3: 0), across lambdas added to other named
definitions (e2: 0), and across lambdas added after it in the same scope.

**What changed.**

- `FreeLocals.lambdaHolders`. MemberNames, StableNames and MonoKeys K4 follow through the holder
  tokens, with no code change. Only MemberNames' doc changed.
- Tests: `LambdaHoldersTest` gained 3 tests ("adding a lambda to another let definition keeps the
  others' names", "editing a lambda's body keeps its name", "lambdas outside every let definition
  are numbered in order"). No other test pinned a holder name. The `NamesConfig` literals in 5
  test files gained `dump = ""`.
- NAME_001, NAME_002 (K4) and the stable-names design doc were updated.
- No flag: the `names.stable` behaviour changed directly.

**What was left, and why.**

- `_lambda_<k>` stays an owner-local ordinal over the final body. Closures carry no source origin
  by then, and a change of owner renames the owner anyway.
- MonoKeys K3's item-local ordinals stay. They live only inside one item's record.

**Checks.**

- The default output changed, as intended. The new reference is
  `/tmp/stable-ids/impl/n8-n9/ref/sid-n9.mlir`: 16,982,292 bytes, against 16,982,439 for
  sid-t3 (−147).
- Against the N8 base, these names changed once: 13,024 spec, 11,710 lambda, 274 tail, 9 hoist
  and 1 caf.
- Census: collisionGroups, mkCollisions, lambdaDupOwners and typeKeyCollisions are all 0, and
  legacy is 0.
- 15,753 source lambdas have distinct tokens. 2,043 of them have a non-empty path, and the
  largest `k` is 78.
- Two native runs gave identical output. The JS-hosted self-compile (11 min 11 s, 12.4 GB) is
  byte-identical to the native output.
- Timing, cold, default flags, single runs:
  - N8: 60.45 s (monomorphization 24.4 s, 7.67 GB).
  - N9: 59.34 s and 59.24 s (23.1 s, 7.69 GB).
- Warm N9: 39.59 s (5.79 GB). The load average was 1.25 at its start, just after `full`.
- Gates (after N9):
  - Elm tests: 918 + 22,964 passed, 0 failed.
  - `full` exited 0: 3,968 + 158 E2E, 399 JS (28 skipped), eco-run 125 cases, "OK: 0 failure(s)".
  - Deviation: the first elm-tests run had 3 failures, because the new tests' module lacked
    `testValue`. It was fixed and the gate was run a second time.
  - Bootstrap was not run.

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
- Source-lambda names (N9). Adding a lambda before a sibling in the same named scope shifts the
  sibling's `:k`, and that renames the specs that take it. The holder's top-level body is one
  scope, so a large holder still has `k` up to 78. Fixture e6 shows this; it is listed in
  `gaps.tsv`. Renaming a `let` definition renames the lambdas in it. `_lambda_<k>` is
  owner-local, so inlining one function into another (R6 iv) renames the lambdas.

## Records

Snapshots `sid-base` (before) and `sid-s4` (after) under `snapshots/lss-loop/`. Patches and
timing logs from the implementation session were kept in `/tmp/stable-ids/` and are not durable;
the numbers above are the record.
