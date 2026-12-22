---
status: done
updated: 2026-12-22
---

# Part 03: order-free output (the remaining blockers)

Part of `incremental-front-end-00-master.md`. Research:
`design_docs/incremental-builds/stable-ids/blockers-research.md` (mechanisms with file and line,
experiments, the 18-row sweep) and `.../blockers-audit.md`.

## Goal

After parts 01 and 02, three things still make unrelated output change on an edit. This part
removes them, and sweeps the pipeline for the same pattern:
1. string-literal globals numbered across the module (back end);
2. JIT data slices and code units cut by position in the module (back end);
3. elections decided by SpecId or discovery order (front end), starting with AbiCloning's
   representative instance.

It also resets the function-local name counters, which do not block correctness but cause
needless cache misses in part 04.

## Which steps part 04 needs

| Group | Steps | Needed by part 04 (front-end cache)? |
|---|---|---|
| A, front-end elections | B1 to B6 | Yes: these change front-end MLIR text for unrelated functions |
| B, back-end numbering | B7, B8 | Not for correctness. They decide whether front-end locality reaches object code and the JIT cache. B8a to B8c must land before part 04 step C1, which changes module order: until they land, that reorder changes every JIT unit digest. |

The two groups touch different code and can be worked on in parallel.

## Status

| Step | State | Evidence |
|---|---|---|
| B1 | **Done 2026-12-22** | `test.shuffle` (Config `TestConfig`, hash token `shuf=<seed>`), `Compiler/Monomorphize/Shuffle.elm`, the `order-shuffle` target (`test/scripts/check-order-shuffle.sh`, `order-shuffle-compare.py`), `ShuffleTest`. Baseline below. |
| B2 | **Done 2026-12-22** | Self-compile under seeds 1 and 2: 0 B2-class differences (seed 1: from 17,147). Two order bugs the switch found are fixed (below). `InlineSimplifyNamesTest`. |
| B3 | **Done 2026-12-22** | Self-compile: 0 B3-class differences (seed 1: from 143). `AbiCloningRepTest`. What remains is B4's (below). |
| B4 | **Done 2026-12-22** | Design below (under B4). Self-compile and E2E: 0 B4-class differences (seed 1: from 20 and 73). Ports are registered in key order. The solver probe (`test.shuffleSolver`) finds the solver's own order dependences, left to part 05 M7 (below). `PostSettleDevirtTest`, `CafDedupeTest`, `ShuffleTest`. |
| B5 | **Done 2026-12-22** | Struct-return promotion is a worklist and parameter-split promotion has no cap; the self-compile output is unchanged by them. Hoists are named by content (257 renamed); a budget overrun is an error. `CafHoistTest`. |
| B6 | **Done 2026-12-22** | Five census paths are hard failures; none fires on the self-compile or E2E. The merge census fires: 13 of 918 merged bodies differ in lambda-set annotations (part 05 M7). |
| B7 | **Done 2026-12-22** | `__eco_str_<xxh3_128>` shared by literals and patterns, counters gone; CGEN_116; `test/codegen/string_literal_names.mlir`, `EcoSplitUnitModuleTest` (one added literal changes one unit). Object locality below. |
| B8 | **Done 2026-12-22** (a to d) | Hash-bucket data slices, name-ordered unit modules, zero-length array declarations, sole-caller trees; CGEN_106 amended; `unit_plan_sole_caller.mlir`, `EcoSplitUnitModuleTest`; the object-level locality gate `jit-locality` (`test/scripts/check-jit-locality.{sh,py}`). Details under "B7 and B8 as built". |
| B9 | Not started (optional; part 03 is done without it) | Left as written: decide after part 04's slices dump. |

**What the switch covers.** `Shuffle.shuffleGraph` permutes SpecIds (nodes, registry, `main`,
call edges, bitsets, `flagsDecoder`, `listCallbacks`, every `MonoVarGlobal` and the `CallInfo`
stamps) and closure numbers after monomorphization; `Lambdas.processLambdaRounds` permutes each
lambda round. Since B4, `test.shuffleSolver` (token `shufs`; `SHUFFLE_SOLVER=1` in the gate
script) makes the same seed reach the solver: work items are taken in a drawn order
(`Monomorphize.pickShuffled`) and each flush round's dirty specs are put back in a drawn order, so
member ids, discovery SpecIds, the `$ka` counter, the mu-tie's candidates and the spec
`mergeConvergedSpecs` keeps all change with the seed. The solver's result depends on that order
(below), so this part is a probe for part 05 step M7, not part of the gate.

**B1 baseline** (eco-b1, whose default output equals sid-t11 byte for byte; 71,134 top-level ops
in the self-compile's text output, the same symbols under every seed). Self-compile, seed 0
against seed 1 (seed 2 alike, 17,190): 17,211 ops differ, 12,911 in SSA numbering only (11,159
lambdas, 1,641 enum nodes, 111 tail and lazy functions; B2's lambda base and enum `nextVar`),
4,134 in `mono_inline_N` names (B2), 102 in both names and stamps, 24 in `_fast_evaluator` stamps,
9 in callback-template lambdas and 8 in both (B3), 23 callback-template callees `@List_cons_$_N` or
`@Basics_max_$_N` (the kernel forwarder: B4). E2E (1,935 programs, seeds 1 and 2; 148 do not
compile, as expected): 2,429 of 3,870 pairs differ, in 76,626 ops of B2 SSA numbering, 5,054 of
B2 names, 39 stamps and 6 callback lambdas (B3), 71 callback-template forwarders (B4) and 5 more
B4 picks outside templates: `Basics_composeL` calling a `Task_fail_$_N` chosen by
`postSettleKernel`'s least SpecId. Nothing fell outside B2 to B4.

**B2 as built.** `mono_inline_N`: `InlineSimplify.optimizeNode` starts each node's counter at one
more than the largest `mono_inline_` index already in it (`maxInlineIndexInNode`), so it is per
node and survives rounds; `mono_cse_N` resets per node; `$ka<N>` resets per solver work item
(`Engine.resetItem`); `_h62ar` takes the hash digits of the spec's stable symbol instead of the
SpecId. `_eta`/`_kv`/`_pi` per definition now follow `names.stable` (they followed
`names.monoKeys`). The lambda SSA base no longer continues from the previous function, and enum
nodes reset `nextVar` as other nodes do. Two order bugs surfaced under the shuffle and are fixed:
of two copies of one lambda queued in one round (`queueSkippedLambdas`), the one with the least
sibling mappings is kept, not the first (5 functions' SSA numbering); and lambda generation now
starts with empty `localEvaluatorParams` and `decoderExprs`. Lambdas are generated after all
nodes, so these held what the previously generated lambda recorded, by local name: in one
self-compile function, seed 2 boxed an `i64` argument of a local tail function that takes it
unboxed (`Borrow.countPoisonedParams`'s lambda). Default output, text: 17,833 ops change from B1
(12,765 SSA numbering only; 4,215 `mono_inline_`, 750 `_eta`, 78 `_kv` renames; 4 capture
orders that follow the renames); bytecode the same size (17,873,195 B).

**B3 as built.** `AbiCloning.Instance` carries `owner` = (spec symbol of the node holding the
closure, the closure's ordinal among that node's closures in the collection walk), and
`joinGroup` makes the instance with the least `owner` the representative. `unanimous`,
`fpUnanimous` and `repFp` stay right because the relations they track are equivalences;
`charFree` is recomputed for the new representative. The debug check at each stamp asked for
above is the existing fence: a group is stamped only while `fpUnanimous` holds, which is every
member's fingerprint equal to the representative's; no extra check was added. A SpecId with no
registry entry (graphs built by hand in tests) sorts by its number. Default output: 148 ops
change from B2 (171 `_fast_evaluator` stamps, 15 callback-template callees); bytecode 17,873,196 B.
The E1 probe of `blockers-research.md` §3 was not rerun.

**Remaining under the shuffle after B3** (eco-b3; all B4's):
- self-compile: 20 ops (seed 1) and 18 (seed 2), all callback-template callees naming a
  kernel forwarder spec (`B4:cb-fwd`: `@List_cons_$_N`, `@Basics_max_$_N` and the like,
  `forwarderAt`'s least SpecId);
- E2E: 68 `B4:cb-fwd` and 5 `B4:fwd` (`Basics_composeL` → `Task_fail_$_N`, `postSettleKernel`)
  in 20 programs.
- Not measurable by this switch: the solver-internal orders above.

The `order-shuffle` target therefore fails until B4 lands (`SHUFFLE_ALLOW=B4:cb-fwd,B4:fwd`
passes today).

Timing (cold and warm self-compile of sid-m0-base, machine load 1.0 to 1.3): before (eco-t11b)
1:00.18 cold, 0:41.04 warm; after (eco-b3) 1:00.56 cold, 0:40.45 warm.

Gates on the B3 tree (snapshot `p03-b3`), 2026-12-22: `elm-tests` 23,141 + 918 passed, 0
failed; `full` 3,969 + 158 + 399 E2E passed, 0 failed (the TLA+ canary warning is the one that
was already there: no runtime code changed); `full-jvm` 2,002 E2E and 115 stress passed, 0
failed; `type-descs-oracle` 0 failing lines (jit 97, aot 97, host 19, jvm 62 equal);
names-locality fixtures e1 to e6 all pass, 0 moved names (e6: the 2 documented gaps). No
bootstrap was run.

**B4 as built (2026-12-22).** The picks of the design under B4: `kernelForwarders` sorts each
kernel's forwarders by spec symbol (`forwarderAt` and `postSettleKernel` take the first that fits);
`CafDedupe.classify` keeps the least (symbol, SpecId); `NullableMaybe.assignNullWords` walks its
candidates in layout-key order; `demandQualifiedFor` takes the least K4 member key under
`names.monoKeys` and the smallest id otherwise, and counts the items with a choice in
`layoutQual.tieChoice` (LSS report). Default output: 16 ops change from B3, all
callback-template callees that now name the least-symbol forwarder (`@List_cons_$_…`); bytecode
17,873,209 B.

Port registrations (`MonoGraph.ports`) came out in the order the solver met the ports; they are now
sorted by key (the runtime registers them by name). Under the solver probe seed 3 had swapped two
ports of `PortEchoIntTest`.

What the solver probe (`test.shuffleSolver`) found on the self-compile (seed 0 against 1 and 2):
- the `B4:cb-fwd` differences are gone (seed 1: 20, seed 2: 18 before);
- the mu-tie never has a choice: `tied=1`, `tieChoice=0` under seeds 0 and 1;
- the solver interns 76,359 members under seed 0 and 76,363 under seed 1, and no output differs
  for it;
- seed 1 renames 3 constructor specs (`Terminal.Chomp` `ChomperOk` twice, `ChomperErr`; 6 ops,
  each a constructor function that is defined and not referenced; seed 2: none). Their shape key
  differs: under seed 1 the settled row holds more holders. `settleCtorRows` folds the non-commutative
  `enrichAnnotations` over the constructor rows in SpecId order, so which rows join first is
  discovery order. A probe compiler with the settle switched off gives 0 differences between seeds
  0 and 1. This is order-dependent in meaning (the row's content, not only its name), the open
  problem part 05 step M7 already lists; it was not forced here. `order-shuffle-compare.py` names
  the class `M7:ctor-row` (an op on one side only, whose body is one `eco.construct.custom`, with a
  twin on the other side that differs only in the symbol's hash).

On E2E (1,935 programs, seeds 1, 2 and 3) the probe finds more, in 40 programs: 154 ops of other
classes, 5 the compare script calls `B4:fwd` and 2 `B2:ssa`. 35 of them are programs with ports
whose differences, where looked at, were the port registration order fixed above (the run
was before that fix). Five differ in substance, not in names:
- another set of specializations (`TestHtmlEventMixedMsgTest` under seed 3: 1,328 against 1,261
  ops; `ListConcatMapTest`: other `List_foldl` and `List_reverse` specs, whose renamed callees
  the script counts as `B4:fwd`);
- another representation (`TestFuzzSmokeTest`: `Rejected` built with `eco.construct.custom`
  against `eco.tag_word`);
- another devirtualization (`StreamReadUntilClosedTest`: `Basics_composeL` calls a `Task_fail`
  spec or the kernel);
- another fold (`DebugToStringTest`: `Array_fromListHelp` projects a tuple or has the constant 32).

So the solver's result is not a function of its demand set alone. That is the open question of
part 05 step M7, and it is left there rather than forced here. The gate (`order-shuffle`) runs
without the probe and tolerates nothing.

`ShuffleTest` gains a check that runs the catalogue under seed 0 and under seed 7 with
`shuffleSolver`, and requires the same spec symbols. New tests: `PostSettleDevirtTest` (two forwarders whose symbols sort against
their SpecIds), `CafDedupeTest` (the least symbol is canonical).

**B5 as built (2026-12-22).**
- Struct-return promotion: `sretFreshGreatest` is a worklist. Every define in the optimistic table is
  checked once; a dropped member puts the members whose result spine calls it at a leaf
  (`sretLeafCallees`) back on the list. No pass limit; `sretFreshFixpoint`, the least-fixpoint
  fallback capped at 7, is deleted. Membership is monotone in the table, so the greatest fixpoint is
  unique and the worklist gives what the old loop gave whenever that loop settled.
- Parameter-split promotion: `psplitFixpoint` repeats its Jacobi pass until the table stops changing,
  with no cap. Not a worklist, a deviation from the row: one pass rescans the whole program, but each
  pass that changes the table adds a split parameter, so it ends; more passes than there are define
  parameters (plus one) would mean a non-monotone pass, and crash. Order-free either way.
- Hoisted constants: a constant-data hoist (every hoist in data-only mode, the default) is
  `CafHoist_hoist_$_<H>`, `H` the `StableHash` of its type's layout key and its body written with
  constructor spec symbols, literals with their lengths, and list, tuple and record structure
  (`CafHoist.dataContentKey`). Equal renders (only lambda sets in an empty list's type can tell two
  apart) get `_<j>` in the order of their old owner names; two renders under one hash crash. A hoist
  that is not constant data (full hoisting, off by default) keeps `<owner>_hoist_<k>`.
- Hoist budget: `Steps.hoist` crashes when `skippedBudget` is not 0 (the overrun count stays testable
  in `CafHoist.run`).
Default output: 1,334 ops change from B4, and with every hoist name erased the two outputs are
equal line for line: 257 hoists renamed (two pairs of equal renders take `_0` and `_1`), nothing
else, so the worklist and the uncapped passes give the old tables. Bytecode 17,855,947 B (shorter
names).

**B6 as built (2026-12-22).** Each path below was a census counter that is 0 on the self-compile;
each is now a hard failure:
- `MemberNames.nameSpecs` (the solver's members) crashes when `memberCycle`, `unknownMember` or
  `collisionGroups` is not 0. The substitution engine's `nameSpecsWithoutMembers` still only counts
  (it has no member table, so its `unknownMember` is expected).
- With `names.monoKeys`, a non-zero `mkMemberCycles` fails monomorphization.
- `Backend.buildContext` crashes when a spec with a node has no stable symbol (`legacySymbols`),
  except for a registry with no symbols at all (a graph built by hand in tests).
- `Expr.lambdaSymbolOf` crashes on a closure the table does not name (`legacyLambdaSymbols`), except
  a negative uid (code generation's own, `BytesFusion.Reify`'s -1) or an empty table.
- With `names.typeDescs` off, a stable type key another type holds crashes instead of being probed
  upward (`probeTypeKey` is deleted). With descriptors on nothing changed: a pair clash already
  crashed, and `typeKeyCollisions` (first-lane clashes, harmless) is still only counted.
  `PortRegistrationTest` loses its test of the probe; the descriptors-on test of the same two
  clashing ports stays.
- `mergeConvergedSpecs`: the census `mergedSpecs` / `mergeBodiesDiffer` (`NAMES` line) compares each
  merged body with the kept one once references to merged specs are redirected and closures are
  numbered in order of appearance (`canonMergedNode`).
  On the self-compile it counts `mergedSpecs=918 mergeBodiesDiffer=13`. With closures renumbered
  but not variables or ⊤ codes, 889 of 906 differed (in a probe with the settle switched off);
  probes printing each differing pair (`Debug.toString`) showed boxed-variable ids, then ⊤
  provenance codes, as the next causes (20 left, then 13). The 13 left differ in lambda-set annotations: 12
  constructor specs whose function fields name different single members (`LSet [50407]` against
  `LSet [50284]`), and one define with a nested `LVar` where the merged spec has an `LSet`. So
  the assertion would fire, and the choice of the smallest SpecId stays. Which body is right is
  the solver's order again, left to part 05 step M7 with the constructor-row settle; the census is
  not a failure.
  Default output equals B5's byte for byte.

**B7 and B8 as built (2026-12-22).** Back end only; the front end and its output are unchanged.
- B7: `stringGlobalName` (`EcoToLLVMRuntime.cpp`) names every non-empty literal and string-case
  pattern `__eco_str_<h>`, `h` the 128-bit `xxh3` of its UTF-8 bytes, high half first;
  `materializeStringGlobal` (`EcoToLLVMTypes.cpp`) creates a global only if its name is absent
  (`EcoRuntime::stringGlobals`, name to text), gives it the module's location, and aborts on another
  text under that name (no probe; test hook `ECO_TEST_STRING_NAME_CLASH`). `stringLiteralCounter`,
  `stringLiteralIndexForOp`, `caseIdForOp` and the case counter are deleted; pattern globals are now
  built deferred like literals. Invariant CGEN_116. On the self-compile the runtime interns 441
  literal Strings at startup instead of 484 (shared globals).
- B8a: `dataSliceCount` (least power of two with room for 2,000 definitions each on average, no
  hysteresis) and `dataSliceOf` (top bits of `xxh3_64` of the name), `EcoUnitLowering.cpp` (since the
  rebase onto master, `EcoSplit.cpp`: see "After the rebase onto master" below); the engine
  and `eco-jit-link-bench` use the count. The self-compile has 32 slices (34 before).
- B8b: `cloneUnitModule` orders a unit module by role, then name. B8d makes the plan's member list
  head first, then names, so the request key's `owned` order is canonical too.
- B8c: lazy unit modules (and data slices) declare array globals with length 0; AOT partitions keep
  the type.
- B8d: `buildUnitPlan` (`EcoUnitPlan.cpp`) builds sole-caller trees: g joins its only direct caller
  f when the call is certain, nothing names g (address taken, global initialiser) and g is not
  `__eco_init_globals` or `main`; a tree is cut under the cap breadth first with children in name
  order, a child past the cap heading a unit with its subtree. Unit ids keep the old DFS head order
  (speculation's order). The self-compile has 76,820 units for 84,220 functions (75,573 before, cut
  first come first served).
- From the audit: `__eco_init_globals` registers rooted globals in name order. The `eco-list-chunks`
  module flag was left as it is (a deviation): it is set only from `main`'s `eco.list_chunks`
  attribute, which follows the `list.chunks` config, so it changes with the config (already in the
  key), never with an edit; recording it per unit would be wrong (every unit must accept chunked
  lists in a chunked program).
- CGEN_106 amended (membership, module order, slices, zero-length declarations); `docs/eco-run.md`.
- Tests: `test/codegen/string_literal_names.mlir` (names, sharing, ASCII and UTF-16, no counter
  names, the clash error, cache off, a JIT run with the cache on and off);
  `test/codegen/unit_plan_sole_caller.mlir`; `EcoSplitUnitModuleTest`: 5,000 globals plus one change
  exactly one slice digest, a reversed module gives the same plan and unit digests, one added literal
  changes only its function's unit.

**Object-level locality gate.** `test/scripts/check-jit-locality.py` runs a base program under
`eco-run --eager --optimize` on an empty cache, then each edited program on a copy of the warm cache,
and classifies each code-unit miss from the two programs' LLVM-dialect modules: new, regrouped, own,
callee (a direct callee, or one reached through `$cap` callees, changed), `str#` (only counter string
names differ) or unexplained; the last two fail. `test/scripts/check-jit-locality.sh` (CMake target
`jit-locality`, local only, about a minute) builds the probes kept in
`design_docs/incremental-builds/experiments/object-locality` (part 02's probe with a new record type
and a new literal, its 800-function variant with a new type, and the AbiCloning probe of
`blockers-research.md` §3 with a new user and with two calls swapped) and runs it; it passes. Before
B7/B8 (the same MLIR, the old `eco-run`):

| Probe edit | code misses before | after | data slices before | after |
|---|---|---|---|---|
| new record type | 30 of 192 (28 `str#`, `__eco_init_globals` unexplained) | 1 of 167 (own) | 1/1 | 1/1 |
| new literal | 52 of 193 (50 `str#`) | 1 of 167 | 1/1 | 1/1 |
| 800 functions, new type | 52 of 194 (50 `str#`) | 2 of 169 (new, own) | 2/2 | 2/2 (descriptor and roots) |
| AbiCloning: new user | 10 of 70 | 9 of 69 (6 new, 1 regrouped, 2 own: `Main_report` and the flipped HOF spec, B9's case) | 1/1 | 1/1 |
| AbiCloning: calls swapped | 3 of 65 (2 unexplained: module order) | 1 of 63 | 1/1 | 0/1 |

The compiler itself under the names-locality fixtures e1 to e6 (MLIR of the B6 front end; base
cold, each edit on a copy of the warm cache):

| Fixture | code misses before | after | data slices before | after |
|---|---|---|---|---|
| e1 new function with lambda | 9 of 75,580 | 11 of 76,829 (9 new, 2 own) | 31 of 34 | 2 of 32 |
| e2 sibling lambda | 14 of 75,584 | 17 of 76,833 (13 new, 4 own) | 31 of 34 | 3 of 32 |
| e3 body edit | 3 of 75,573 | 3 of 76,820 (1 own, 2 callee) | 0 of 34 | 0 of 32 |
| e4 new generic instance | 1 of 75,573 | 1 of 76,820 (regrouped) | 0 of 34 | 0 of 32 |
| e5 new constructor | 10 of 75,573 (4 unexplained under the direct-callee classifier) | 11 of 76,820 (3 own, 8 callee) | 26 of 34 | 6 of 32 |
| e6 lambda before sibling | 23 of 75,578 | 25 of 76,826 (22 new, 1 regrouped, 2 own) | 31 of 34 | 10 of 32 |

After: no `str#` or unexplained miss anywhere. These compiler edits add no literal, so code misses
were already near the edit; the data slices are what B8a fixes (31 of 34 slices missed after a new
function, 2 of 32 now). The before run classified with the first version of the script (direct
callees only); its 4 e5 "unexplained" are closure wrappers whose `$cap` callee imports a changed
function, which the final classifier counts as callee (not rerun before). The few more code misses
after come from finer units (new lambdas head units of their own instead of joining a neighbour).

Timing (single runs). Before (old `eco-run` and `eco-boot-native`, machine idle at the start):
Bench (`examples/benchmarks`, 1.8 MB MLIR, `fib` once) cold `eco run` 2.27 s, warm 1.51 s, AOT
`-O2` 5.21 s; the compiler (18 MB MLIR) `eco-run --eager` cold 106.0 s, warm 38.8 s, warm lazy
25.0 s, AOT `-O2` 57.5 s (3.7 GB). After (`timing.sh after`, 2026-12-22, its binaries in
`/tmp/stable-ids/impl/b7-b8/after`, byte-identical to the build's `eco-run`; quiet machine, load
under 1 at the start, the higher loads during the compiler runs are their own threads, as before):
bench cold 2.77 s, warm 1.65 s, AOT 5.30 s; the compiler cold 107.0 s, warm 39.6 s, warm lazy
24.3 s, AOT 57.0 s (3.8 GB). So the compiler runs are unchanged within noise (+0.9 %, +2.0 %,
-2.9 %, -1.0 %); the bench's cold run is 0.5 s slower (one run each, not investigated; its warm
run and AOT are within 0.15 s).

Gates on the B7/B8 tree (snapshot `p03-b8`; not split into a B7-only `p03-b7`), 2026-12-22: new lit
tests `string_literal_names` and `unit_plan_sole_caller` pass, `EcoSplitUnitModule` 6/6, the
`jit-locality` probe gate PASS. `full` was stopped part way, by the user's instruction, while in
`test/test`; every suite that had reported was clean (14/14, 39/39, no FAIL), and the TLA+ canary
warning it printed (M1 TypeGraph.cpp, M6 atexit) was already there before this step and names no
file it changed. `bootstrap` (once): JS fixed point (Stage 4b) and native fixed point (Stage 8c)
pass, Stage 9a and the timing table complete; then `eco-run-cli` 23 cases, 6 failed (warm,
dev-hello, dev-debug, argv-contract, dev-argv, handover-state), rc=1. The first five fail building
the installed eco/system package (`IO error: file not found:
~/.eco/0.3.0/packages/eco/system/1.0.0/src/Stream/Internal.elm`); that package directory was
rewritten at 10:25, during the check, by another agent's concurrent `eco-r2c` compiles of eco/system
programs, which share `~/.eco`. handover-state (SigIgn differs from its baseline) is not explained.
The same check passed on the earlier bootstraps (`t8-t11`, 23/23). It was not rerun, by the rule of
one run per gate. **Not run, by the user's instruction:** `full-jvm`, `type-descs-oracle`,
`order-shuffle`, the after timing. `elm-tests` is not needed (no Elm changed).

**The fix-up (step `b8-fix`, snapshots `p04-b8fix-base` to `p04-b8fix`, 2026-12-22).** The next
`full` (on the part 04 C0/C1 tree) failed 2 of 3,974, and the bootstrap's handover-state was
unexplained. All three were tests encoding the old behaviour or racing; no runtime code changed.
- `JitLink/lazyDataSlices` (got 1 slice, wants at least 3): `dataSliceGlobals = 1` used to mean one
  object per global. Under B8a it means `dataSliceCount(3, 1)` = 4 hash slices, and `idp`, `idp2`
  and `idp3` all hash to slice 0 (top two bits of `xxh3_64`), so the three empty slices define
  nothing and only one object links. The fixture (`slicedChainGlobals`, `JitLinkTest.cpp`) now picks
  the two extra globals' names with `dataSliceOf` so the three land in three slices; the checks
  (at least 3 objects, one row and hash each, the program crossing them) are unchanged.
- `JitHot/TierFactsImportCopies` (an owned definition differs between the tiers): it did not. The
  test printed each owned function with the generic printer, which numbers SSA values across the
  whole module; B8b's canonical order changed where the tier-1 module's import copy (`lam$cap`) is
  numbered, so `consume` printed as `%arg3`/`%24..` against `%arg0`/`%18..`, the same body. The
  test now prints each owned definition with `OpPrintingFlags().useLocalScope()` and names the
  differing function with both texts on failure (`JitHotUnitsTest.cpp`, `ownedPrinted`).
- `eco-run-cli/handover-state` (the failure line is SigBlk `fffffffe7ffbfeff`, not SigIgn: the
  SigIgn difference is bits 32 and 33, which the check masks; that caller had them ignored): a race
  in the test's spy, not eco and not B7/B8, and not the caller's dispositions (plain foreground,
  `nohup` and background runs of a spy-like script: 0 of 300 each). `spy.sh` read
  `/proc/$$/status` with a forked `grep`; dash 0.5.12 blocks every signal around its `vfork` and
  clears the mask only after the child has exec'd, so a child that runs first sees dash's own
  all-blocked mask (exactly `fffffffe7ffbfeff`, glibc's full set). Pinned to one CPU it shows in
  4 of 300 runs, with a busy sibling in 28 of 300, which is why it failed only under load.
  `check-eco-run-cli.sh`'s spy now reads its status with builtins (`while read`), before forking
  anything: 0 of 300 under the same contention, and it still reports an inherited mask (SIGUSR1
  blocked by the caller shows as `0000000000000200`). The other five cases of that run were the
  concurrent `~/.eco` rewrite (above).

Gates on the fixed tree, once each: `full` PASS (3,974/3,974 `test/test`, E2E 399/399, the same
TLA+ canary warning, M1 `TypeGraph.cpp`, which this step does not touch); `full-jvm` PASS (JVM E2E
2,002/2,002, stress 115/115, classfile 82, dialect 37, lowering 48, compat 18); `type-descs-oracle`
PASS (jit 97/97, aot 97/97, host 19/19, jvm 62/62); `order-shuffle` PASS (1,934 programs, 0
differences); `jit-locality` PASS (the table above, unchanged); `bootstrap` PASS: JS fixed point
(Stage 4b), native fixed point (Stage 8c), Stage 9b, `eco-run-cli` 23/23 (handover-state passes).
This bootstrap covers part 04 C0/C1 too. Logs `/tmp/stable-ids/logs/b8-fix-*.txt`.

**Remaining order dependences after B6**, and their owners:
- the solver's result as a whole (specializations, representations, devirtualization and folds
  differ under the solver probe in 5 E2E programs): part 05 M7;
- the constructor-row settle (`settleCtorRows`), the only difference on the self-compile under
  the probe: part 05 M7;
- the merged-spec body (`mergeConvergedSpecs`, 13 differing bodies): part 05 M7;
- the mu-tie's smallest member id when `names.monoKeys` is off: part 05 M7 (no stable member key
  during the solve); `tieChoice=0` on the self-compile;
- member interning and the order of the solve (76,359 against 76,363 members): part 05 M7; no
  output difference;
- a hoist that is not constant data (full hoisting, off by default) keeps its owner-based name;
- a new sharer can still flip the AbiCloning representative: B9;
- back-end numbering (strings, JIT units, data slices): B7 and B8 (done, below).

Timing (self-compile of proj-base, `--stats`, machine load 1.4 to 1.8): before (eco-b3) 1:01.35
cold (1:00.92 on a recheck), 0:41.73 warm; after (eco-b6) 1:00.06 cold, 0:42.00 warm. Peak RSS
7.74 GB before, 7.72 GB after.

Gates on the B6 tree (snapshot `p03-b6`; `p03-b4` and `p03-b5` are the step states split from
it), 2026-12-22:
- `elm-tests`: 23,132 + 918 passed, 14 failed. 13 of them were `ShuffleTest`'s renumbering check under
  the solver shuffle, which is now behind `shuffleSolver`; one was `PortRegistrationTest`'s probe
  test, now removed. Those modules and the config tests, rerun after the fix: 353 + 393 + 22 passed,
  0 failed.
- `full`: 3,969 + 158 + 399 E2E passed, 0 failed. The TLA+ canary warning is the one that was
  already there.
- `full-jvm`: 2,002 E2E and 115 stress passed, 0 failed.
- `type-descs-oracle`: 0 failing lines (jit 97, aot 97, host 19, jvm 62 equal).
- `order-shuffle` with seeds 1, 2 and 3, self-compile included, nothing tolerated: 0 differences
  (1,935 programs, 148 skipped; self-compile 72,339 ops). The first run had the solver shuffle on
  and is the probe reported above.
- Names-locality fixtures e1 to e6: all pass, 0 moved names, the same counts as after N9 (e6: the 2
  documented gaps).

`full` and `full-jvm` ran before ports were sorted and `shuffleSolver` was split off. A run of
`full` filtered to the port programs (`TEST_FILTER=Port`) afterwards passed 53 of 53 E2E tests;
its eco-run quick leg then stopped because no test matched the filter. No bootstrap was run.

**After the rebase onto master (2026-12-22/23).** Master brought its own data slicer (tiering 12,
B1: `planDataSlices` and `cloneDataSliceModule` for the parallel startup path, `dataSliceExportedNames`
for the unit manifest's pre-link check, a facts-only `dataSliceCount(const SplitFacts &, n)`), which
cut slices by position (the k-th run of 2,000 definitions in node order). Two slicers would have
disagreed on which slice holds a global, so the manifest's slice ids, the parallel path and B8a's
serial path would have named different objects `eco-data.<k>`. Now there is one design, B8a's:
- `dataSliceCount(uint64_t definitions, unsigned perSlice)` and `dataSliceOf(name, slices)` moved to
  `EcoSplit.h`/`.cpp` and are the only slice functions (the facts overload is gone; callers pass
  `splitFactsGlobalDefinitions(facts)`).
- `DataSlicePlan` records the count and, per definition (in member order, which B8b makes name
  order), its name-hash slice and per-slice definition lists; `cloneDataSliceModule` keeps the
  definitions hashing to `part` and fails on a part past the count; a demoted definition of another
  slice is declared with array length 0 (B8c), as `buildDataUnitModuleFor` does.
- `dataSliceExportedNames` lists the facts' exported definitions hashing to `part`, in name order.
- `buildDataUnitModuleFor` (serial path, oracle) is unchanged. Checked equal: `eco-native-lower-check
  --data-slices-check` at 2,000, 50 and 7 per slice on a bundle (`Bench.mlir`: 4, 128 and 1,024
  slices identical) and `--program-items-check --twice` (6,945 units, 4 slices, unbound-facts
  names equal); `JitStartupTest` (now also checks each held definition's hash; 40 definitions at
  one per slice give 64 slices, not 40), `EcoSplitUnitModuleTest`, `JitLink/lazyDataSlices`.
- B8b's role-then-name member order: the only consumers of `unitModuleRoles` are `cloneUnitModule`
  and `planDataSlices`, which both walk the list in order; nothing assumed node order.
- B8c, B8d and B7 survived the merge (line check against snapshot `p04-c3`); master's new code has
  no assumption about string-global names.
- Invariant ids renumbered (master kept its ids): CGEN_109 to CGEN_114 (TypeDescriptors), CGEN_110
  to CGEN_115 (TypeDescriptorLowering), CGEN_111 to CGEN_116 (StringGlobals), CGEN_112 to CGEN_117
  (ModuleStructure), HEAP_107 to HEAP_109 (TypeDescriptorRegistration). CGEN_106, CGEN_111
  (JitPreparedModule) and JITC_006 amended to name the one slice assignment. Gates: part 04,
  "After the rebase onto master".

## Steps

### B1. The order-shuffle switch (test only)

A test-build switch that permutes SpecId assignment and the lambda queue order, renumbering
consistently through the graph and registry. Steps B2 to B5 are gated on it (see Gates), and
part 04's gate G3 and part 05 reuse it. A step passes when the self-compile and the end-to-end
programs produce identical output under two permutations. Without it, a wrong election would
first show up in part 04.

### B2. Function-local name counters (front end)

- **Today:** `mono_inline_N`, `mono_cse_N`, `$ka<N>`, `_kv<N>`, `_eta<N>`, `_pi<N>` are numbered
  over the whole pass or run; `_h62ar<specId>_<i>` embeds a SpecId. Lambda SSA numbering continues
  from the previous function. `mono_cse_N` (CSE) and `_h62ar` (arity raising) come from passes
  that are off by default.
- **One of them is a naming bug, not only a cache miss.** `_pi<N>` is appended by the pre-mono
  inliner from one counter for the whole graph. A lambda in an inlined body can capture such a
  local, captured names are hashed into lambda-set member tokens, and tokens go into spec
  symbols. So an unrelated inline elsewhere can rename specs. Fix it first: a per-definition
  counter, or leave the suffix out of captured names when hashing tokens. Check `_kv<N>` and
  `_eta<N>` for the same path. This closes a gap in part 01.
- **The others** reach local names only. Part 04 fingerprints each optimized node, so a run-wide
  counter inside a node makes an unrelated edit change the fingerprint: a needless miss, not a
  wrong hit.
- **Already done under a flag:** with `names.monoKeys` on (part 01 step N6), `_eta`, `_kv` and
  `_pi` are numbered per definition and kept across rounds. What remains for them is to make
  that the behaviour whenever stable names are on, and to re-measure names.
- **Change:** make each counter per node (per definition for the pre-mono ones) and keep it
  across that node's rounds. Never reset it at each visit: the inliners run several rounds over a
  node and their substitution relies on no two binders in a node being equal. Start from one more
  than the largest index already in the node, or store the counter with the node. `mono_cse_N`
  may simply reset per node, because CSE runs once. Drop the SpecId from `_h62ar`. Stop the lambda
  SSA base continuing the previous function's (one line, `GenerateMlir/Lambdas.elm`).
- **Tests:** inline the same callee into one node in two rounds and check that no binder shadows
  another; the order-shuffle gate of step B1, with text output.

### B3. AbiCloning: order-free representative (front end)

- **Today:** instances of a lambda-set member are grouped by capture layout while walking nodes
  in SpecId order; the first becomes the representative, and every stamped call site names it
  (`_fast_evaluator = @<rep>`). Confirmed by experiment: adding a user module changed the name in
  two untouched functions, and so did swapping the order of two calls inside one function with
  no new code. On the self-compile there are 36,888 stamps in 16,193 functions.
- **The change:** elect the instance with the least key (owner symbol, closure ordinal within
  the owner). About 25 lines in `MonoOpt/AbiCloning.elm`. A reorder no longer flips it. A new
  sharer still flips it when its symbol happens to be the least.
- **Later, as step B9 (decide after measuring B3 with part 04's slices dump):** stamp a symbol derived from the
  member and layout, and emit it once as an alias or a forwarder to the elected instance, in that
  instance's unit. A change of representative then touches two units and no call site. About 60
  lines across `AbiCloning`, `Expr`, `Functions` and `EcoToLLVMClosures.cpp`. A forwarder costs a
  jump; check alias support in both JIT linkers before choosing an alias. Stamped targets often
  end in `$cap`, a twin made by a back-end pass keyed on symbol names: check that this rewriting,
  the gc-leaf facts and the split's fact check all see through the alias or forwarder.
- **Tests:** a hand-built graph with three instances whose owner symbols sort differently from
  their SpecIds; renumber SpecIds throughout the graph and registry (not only permute the array)
  and require identical stamps. The E1 probe (the experiment in `blockers-research.md` §3): the
  reorder edit leaves the two library functions' text unchanged. A debug check at each stamp that
  the elected instance's fingerprint equals every group member's: a stamp is trusted at run time,
  so a wrong one is a silent miscompile.

### B4. Kernel forwarder and the other min-SpecId picks (front end)

- `forwarderAt` and `postSettleKernel` pick the minimum SpecId among candidate forwarder specs:
  pick the least symbol instead. About 10 lines.
- `CafDedupe` picks the smallest SpecId as the canonical CAF: least symbol. It is off by default;
  fix it so turning it on does not reintroduce the problem.
- `NullableMaybe` reports the first conflict in insertion order: sort candidates by type key.
- The solver breaks a tie between candidate members of a recursive lambda set by the smallest
  member id. No stable member key exists at that point: tokens are computed after
  monomorphization, and raw member keys hold run-wide ids. This needs a design first: either
  tokens computed during the solve, or a tie-break on (holder name, ordinal within the holder).
  Medium size. It is not needed by part 04; part 05 step M7 depends on it.
- The hashed-worker template (`$hashed`) is built from the first call site found: build it from
  the least symbol, or show that the choice does not reach output.
- Closure kind ids for members without a stable hash take a counter: part 01 step N10.
- **Design (2026-12-22, written before the code; checked against NAME_001, NAME_002, LSS_018).**
  Every pick that follows SpecId or member-id order becomes a pick by a key that names the thing
  itself, or is shown not to reach output:

  | Pick | Today | Becomes |
  |---|---|---|
  | `forwarderAt`, `postSettleKernel` | least SpecId among the kernel's forwarder specs at the layout | least spec symbol: `kernelForwarders` sorts each kernel's list by `ownerSymbol` (`StableNames.symbolOf`) and the first match is taken. Every candidate only forwards its parameters to the same kernel, so any is correct |
  | `CafDedupe` canonical | smallest SpecId | least (`symbolOf`, SpecId) |
  | `NullableMaybe` dropped candidate | the cycle member the walk enters first, in `LayoutMap` insertion (SpecId) order | candidates walked in layout-key order (`Mono.toComparableLayoutType`) |
  | μ-tie (LSS_018) | smallest member id among the qualified ids the demand carries for one lambda key | under `names.monoKeys`, the least K4 member key (`MonoKeys.memberKey`, a stable key computed during the solve: option 1 above). Default (`names.monoKeys` off): no stable member key exists during the solve (member keys hold family numbers and types that hold member ids), so it stays the smallest id, and the new census `tieChoice` counts the items where there is a choice at all |
  | `$hashed` template | first call site reached, reverse node order | unchanged: shown not to reach output. The template contributes a region (no location reaches MLIR, NAME_002), a `Hash.hashed` kernel reference whose type differs between sites only in its lambda-set annotation (kernel calls are lowered by ABI type), and a `CallInfo` (a kernel call's staging is a function of the kernel's type). Under every shuffle seed no `$hashed` worker differs |
  | `mergeConvergedSpecs` kept body | smallest SpecId | unchanged here. B6 measures whether the choice can matter (it can: 13 of 906 merged bodies differ, see B6), which leaves it to part 05 step M7 |

  The member key alternative "(holder name, ordinal within the holder)" does not work for the μ-tie:
  every candidate id of one lambda key comes from the same source lambda, so all share holder and
  ordinal; they differ only in qualifier and capture signature, which is what K4 hashes.
- **The shuffle can reach the solver now.** `test.shuffle` with `test.shuffleSolver` also takes
  the solver's work items in a drawn order (`Monomorphize.pickShuffled`: one of the first eight pending items, drawn from the seed
  and their SpecIds) and puts each flush round's dirty specs back in a drawn order. The worklist is a
  set of pending specs, so any order is one the algorithm permits; SpecIds, member ids, the `$ka`
  counter, the μ-tie's candidates and `mergeConvergedSpecs`' kept spec all change with the seed.
  What it found is under Status: the solver's result itself depends on the order, so the solver
  part is a probe, kept out of the gate.

### B5. Fixpoint caps and hoist names (front end)

| Item | Today | Change |
|---|---|---|
| Struct-return promotion | a greatest fixpoint in SpecId order capped at 31 passes; if it has not settled, the whole program falls back to a different, order-dependent table capped at 7 | a worklist over callers of removed members, with no cap. Each pass removes at least one member, so it terminates. The membership test is monotone in the table, so the greatest fixpoint is unique and the worklist gives today's result whenever today's loop settles; only programs that hit the fallback change. Delete the fallback. Gate: compare against the old function on the self-compile. About 30 lines, `GenerateMlir/Backend.elm`. |
| Parameter-split promotion | order-free but capped at 5 passes | a worklist, no cap. About 15 lines. |
| Hoisted constants | `<ownerSym>_hoist_<k>`: the owner is the least-symbol user and `k` an ordinal within it, so a new sharer or an earlier hoist renames it and its slot | name by content: a hash of the hoisted body and type, rendered with stable symbols and type keys. Today's sharing key cannot be used as it is, because the body holds raw SpecIds and member ids. About 40 lines, `MonoOpt/CafHoist.elm`. |
| Hoist budget | 8,192, first come in SpecId order; overruns are already counted | make an overrun a hard error; it does not bind (254 hoists on the self-compile) |

### B6. Guards for paths that should never run

Several order-dependent paths sit behind census counters that are 0 on the self-compile. Turn each
into a hard failure so it cannot silently start mattering:
- member-cycle tokens in spec naming (`memberCycle`), and the cycle markers in the structural
  member keys of part 01 step N6 (`mkMemberCycles`), which depend on where the cycle is entered;
- the spec-symbol clash suffix (`collisionGroups`);
- the legacy names used as a fallback when stable naming finds no key (`legacySymbols`,
  `legacyLambdaSymbols`, `unknownMember`);
- type-key probing, in the descriptors-off path only (gone once part 02 step T12 lands). With
  descriptors on, the `typeKeyCollisions` counter also counts harmless clashes of the first hash
  lane alone, so do not fail on the counter itself.

Also: the pass that merges converged specs keeps the smallest-SpecId body. Add an assertion that
the merged bodies are equal after rendering SpecIds and lambda ids as stable names (raw bodies
differ in fresh ids); only if it can fire does the tie-break need changing.

### B7. String globals named by content (back end)

- **Today:** `__eco_str_N` and `__eco_str_case_<id>_<i>` are numbered in demand order over the
  module. Function bodies refer to them by name. Confirmed by experiment: one literal added to
  the first function changed 51 other functions by renumbering alone, and 52 of 193 JIT units
  missed. On the self-compile, 2,495 functions hold a literal.
- **Change:** name each global `__eco_str_<h>`, `<h>` the 128-bit `xxh3` (`llvm::xxh3_128bits`,
  in LLVMSupport of the pinned LLVM; the back end does not use it yet) of the literal's UTF-8
  bytes in 32 hex digits. Literals and case patterns share the same function and the same
  globals. Create a global only if its name is absent; a different text under an existing name
  is a lowering error, never a probe. Delete both counters and the op-to-index maps.
- **Details the change must get right:**
  - Keep a name-to-text map for the lookup and the clash check. Initializers are built late and
    a symbol lookup walks the module, so the global itself cannot serve as the record.
  - The shared global must carry nothing from its first demander: give it the module's location,
    not the demanding op's. Text-mode input has real locations and unit digests include them.
    Its position in the module stops mattering once B8a and B8b sort.
  - The clash test needs a test-only hook that forces two texts onto one name.
- **Why content alone is enough:** the global holds only the literal's bytes; the String object
  is built at run time from the bytes and length.
- **Side effect:** deduplication. The self-compile has 18,249 string globals for 6,945 distinct
  texts.
- **Where:** `runtime/src/codegen/Passes/EcoToLLVMTypes.cpp`, `EcoToLLVMControlFlow.cpp`,
  `EcoToLLVMRuntime.cpp`, `EcoToLLVMInternal.h`. About 60 lines.
- **Later, with separately compiled units:** `linkonce_odr` plus COMDAT for the bytes global and
  its slot, with the same reachability amendment as part 02 step T13.
- **Tests:** a lit test (one global per distinct text, literal and pattern share it, ASCII and
  UTF-16 element types, no `__eco_str_case_`); a unit-digest test (module M and M plus one
  literal: every other code unit's digest is equal); a clash test; an end-to-end program run with
  the literal cache on and off.
- **Invariant:** new CGEN row, "string globals are named by content".
- **Sharing is sound (checked in review against the code):** literals and case patterns use the
  same element-type rule and the same runtime calls; interning is keyed by the global's address,
  and equal text means equal bytes and length; the empty string has no global on either path;
  the UTF-8 strings setting changes only the runtime object, not the global. It has not been
  built or run.

### B8. JIT units and data slices as functions of stable names (back end)

| Sub-step | Today | Change | Size |
|---|---|---|---|
| B8a data slices | cut every 2,000 globals in module order; confirmed: one added type missed both slices of a 3,674-global probe, one with none of its globals changed | slice = top bits of a hash of the symbol; slice count a power of two that is a pure function of the definition count (a size class; no hysteresis, which would make the count depend on the previous build and break clean-equals-incremental; crossing a class boundary reslices everything once); sort within a slice by name | about 50 lines, `EcoUnitLowering.cpp`, `EcoLazyEngine.cpp`, `EcoUnitLoweringKey.cpp` |
| B8b unit module order | a unit's module is built in source-module order and the cache digest prints it in that order; confirmed: an unchanged function missed because it moved relative to its callees | build unit modules in symbol-name order (owned members, then copies, then declarations). Sort the unit's owned-member list itself where the plan is made, not only in the key: the key keeps member order on purpose, because it is also the body and slot order | about 10 lines, `EcoSplit.cpp` (`cloneUnitModule`) |
| B8c array declarations | a unit that declares `__eco_type_roots` prints its length, so the globals initialiser misses whenever a type is added | declare array globals as zero-length arrays, in lazy JIT unit modules only. The same code builds AOT partitions, whose output CGEN_106 promises is unchanged, so restrict the change to units. The declarations are used only by address, so a zero length is safe. | about 6 lines, `EcoSplit.cpp` |
| B8d unit plan | units are grown breadth-first under a 1,024-op cap, first come first served; confirmed: an untouched function was evicted from its unit when a neighbour grew | sole-caller trees: a function joins the unit of its only direct caller, otherwise it heads its own unit; no size-ordered competition | about 80 lines, `EcoUnitPlan.cpp` |

- **Why not one function per unit:** the setting exists, and the self-compile plan is already
  94 % single-function units (74,349 units for 82,722 functions). But it was measured when the
  cap was chosen (`plans/eco-run-jit-05-lazy-engine.md` §13.2 and §13.4): +3.7 % total time and
  +0.40 ns per stub call. Measure it again only as the comparison.
- **Cost of sole-caller trees:** "only direct caller" is a whole-program fact, so a new caller
  anywhere moves the callee out of its caller's unit. That is two units missing on such an edit,
  which is acceptable.
- **Platform note:** data slices exist only with JITLink (Linux x86-64). They were introduced to
  bound a link-time cost: JITLink's duplicate-name check under assertions is quadratic per graph
  (`plans/eco-run-jit-11-jitlink.md`). B8a reuses them for cache locality, so slicing must be
  kept even if that plan finds it unnecessary for link time. With RuntimeDyld (macOS, Windows,
  aarch64) the data unit is one cache entry and misses on any global change; locality there needs
  a multi-object data link, which is not scheduled here.
- **AOT partitions:** functions are packed greedily by cost and the partition count depends on
  the core count, so any edit reshuffles them. There is no AOT object cache yet, so this is
  recorded, not scheduled: partition by hash bucket of the unit head, count from a size class.
- **Also in this step, from the audit:** `__eco_init_globals` registers rooted globals in module
  order, so part 04's reorder would change it: sort by name. The `eco-list-chunks` module flag is
  set program-wide, so its first or last use changes every unit's digest: record it per unit or
  set it always.
- **Allowed miss reasons** for the object-level locality gate (see Gates): a function's own change; a change to a copy it
  imports; a change to its solo or cap facts; a unit regrouping under B8d.
- **Tests:** 5,000 generated globals plus one, sized away from a size-class boundary: exactly one slice digest changes; two modules that
  differ only in function order give equal unit digests; the E1 probe as a script: after its edit,
  misses are the edited and new units plus data slices only.
- **Invariant:** amend CGEN_106 (unit membership and module order depend only on stable symbols).

### B9. A member-named alias for the AbiCloning representative (optional)

Described under B3. Decide after part 04's slices dump shows how often a change of
representative causes misses.

## Gates for the whole part

- `elm-tests`, `full`, `full-jvm`, bootstrap (names and elections change, so expect one
  re-baseline of the fixed point).
- **Order shuffle** (step B1): steps B2 to B5 each pass when output is identical under two
  permutations.
- **Object-level locality**, after B7 and B8: rerun part 02's probe (one type added, one literal
  added) and the AbiCloning probe of `blockers-research.md` §3, as scripts kept in the repo. JIT
  code-unit misses must equal the functions that changed for one of the allowed miss reasons
  listed under B8.

## Order

Steps are numbered in the order to do them. B1 to B6 are front end, each independently
testable. B7 and B8 are back end and can run in parallel with them; B8a to B8c must land before
part 04 step C1. B9 is decided after part 04's slices dump shows whether it is worth it.

## Not done here, with reasons

| Item | Reason |
|---|---|
| AOT partition stability | no AOT object cache yet (see B8) |
| Data-slice locality under RuntimeDyld | needs a multi-object data link (see B8) |
| Text-mode MLIR input carries source locations into unit digests | only hand-written fixtures use text input |
| Bytecode string and type tables numbered by first use | removed by per-unit fragments in part 04 |
| JVM classes packed by position | no JVM unit cache (master plan, out of scope) |

## Open decisions

| # | Decision | Recommendation |
|---|---|---|
| 1 | Hash for string names: `xxh3` 128-bit, or two 52-bit `StableHash` lanes as for descriptors | `xxh3`: it is in LLVMSupport, and these names are minted only in C++ |
| 2 | One function per JIT unit, or sole-caller trees | Sole-caller trees; one per unit was measured at +3.7 % |
| 3 | Member-named alias for the AbiCloning representative (B9) | Decide from the measured miss rate after B3 |
