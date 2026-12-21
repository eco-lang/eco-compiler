---
status: not-started
updated: 2026-12-21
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
