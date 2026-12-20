---
status: partial
updated: 2026-12-20
remaining: "Built and measured behind ECO_RUN_TIER_TEST_SWAP (default off). Ruled: U9 kept the eager form behind the test switch and U13 (2026-12-20) shipped the lazy form of step 11 (plans/eco-run-tiering-11-lazy-loop-entries.md) on by default, reusing this phase's admission, sites and transfer (CGEN_109, HEAP_107); eager stays reachable only through ECO_RUN_TIER_TEST_SWAP. Open: the held gates (full, check, bootstrap, the whole test binary, stress-test, Docker/musl, macOS, Windows); the measurement was one run per arm with count-loops only (no sampler rows, no W2/W5/W6b, no 4-CPU rows); L9 (masked check) not built because the check read below 2 %."
---

# `eco run` tiering, phase 8.5: hot loop swapping (on-stack replacement), an exploration

Phase 8.5 of the series indexed in `plans/eco-run-tiering.md` (the index; its Part 3 is the
contract and wins over this file on every name and constant it fixes). It runs **after step 08
(tooling) and before step 09 (tuning)**, so 09's rows and step 10's final keep-or-drop record
include it. It was added by user ruling U5 (index Part 9). Its own sub-steps are named L0-L10.

Kind: **product code behind a test-only switch, plus a measurement** (the form of phase 6.5).

Today a tier-up redirects a unit's slots. Calls made afterwards run tier-1 (`-O2`) code. A call
that is already running stays in tier-0 (`-O0`) code until it returns. A program that spends its
time inside one long call of a loop never leaves `-O0`. This phase moves such a running call into
tier-1 code at a loop back edge.

"Verified" means read in the code, or checked on an existing artifact, on 2026-12-19, in the tree
as phase 6.5 left it (the combined detectors `Both` and `BothLoops` are already in
`EcoTiering.h`). Steps 07 and 08 are not built; what they will provide is taken from their plans
and marked **(07)**, **(08)**. Anything not checked is **UNVERIFIED**.

**Terms used in this plan.**

- *Activation*: one running call of a function, with its stack frame.
- *Loop*, *header*, *latch*, *back edge*: a natural loop of a function's LLVM IR; the block every
  iteration enters; a block that branches back to the header; that branch.
- *Translated IR*: a unit's LLVM IR as `mlir::translateModuleToLLVMIR` returns it, before any pass
  of the backend has run.
- *Live-in* of a loop: a value that is defined outside the part of the function reachable from the
  header and used inside that part, or a phi of the header. The live-ins are the whole state a
  second copy of the function needs in order to continue from the header.
- *Swap site*: the check and the cold transfer code that tier-0 code carries on one back edge.
- *Loop entry*: a function in a tier-1 object, named `__eco_loop.<k>.<f>`, that is function `f`
  entered at the header of its loop number `k`.
- *Swap word*: one 8-byte word per unit in a page of the engine. It is 0 until the unit's tier-1
  object is published, and then holds the address of the unit's *swap table*, the array of its
  loop entries' addresses.
- *Transfer area*: 32 words in the same page through which a swap site hands the live-ins to a
  loop entry.
- *Transfer* (or *swap*): one activation moving from tier-0 to tier-1 code at a swap site.

---

## Goal

1. **Swap sites in tier-0 code.** With loop swapping selected, a tier-0 object of a unit that may
   tier carries, on each back edge of each admitted loop, a load of the unit's swap word and a
   branch that is not taken while the word is 0.
2. **Loop entries in tier-1 code.** The unit's tier-1 object carries one loop entry per admitted
   loop, beside the ordinary `__eco_hot.<f>` bodies.
3. **The transfer.** When the word is not 0, the swap site stores the loop's live-ins into the
   transfer area and jumps to the loop entry with a guaranteed tail call. The tier-0 frame is
   gone before the first instruction of the loop entry runs. The activation finishes in tier-1
   code and returns to the original caller.
4. **A switch, test hosts only.** `ECO_RUN_TIER_TEST_SWAP=off|check|on|only`, default `off`.
   Nothing is documented as a product option. With `off`, every object, key and leg is as step 08
   left it.
5. **Every detector.** Swapping does not depend on how a unit became hot. It is built and
   measured under `sample`, `count-loops` and the combined modes, so that step 10 can offer
   sampling, counting, or both, each with or without swapping (U5).
6. **A measurement and a decision record** with a rule fixed before any row is taken ("Measurement
   protocol").

Under user ruling U3 no figure of this phase stops the series. A wrong output, a failing test or a
soundness failure does.

### Non-goals

- **No frame reconstruction from stack maps** (classic OSR, option B below). No deoptimisation, no
  transfer from tier 1 back to tier 0, no third level.
- **No transfer anywhere but a loop back edge.** A deep non-tail recursion that is running in
  tier-0 code stays there, as today (index D18 is unchanged).
- **No swap for a unit that cannot tier**: the data unit, pinned units, units above
  `kTierMaxUnitOps` (2,048 ops), units whose tier-0 lowering is not `abiStable` (D19), abandoned
  units. Bench `dc-list-mapn` spends its time in one function of 8,036 ops; this phase does not
  help it. Raising the cap is 09's question.
- **No change to detection.** Thresholds, the sampler, the counters and `kTierHotCalls` are not
  touched. No detector is chosen.
- No new eco dialect op, no change to the Elm compiler, to the MLIR pipeline, to AOT objects, or
  under `runtime/src/allocator/`.
- No change to any default, to `--tier`, `ECO_RUN_TIER`, `docs/`, or `--help`.
- macOS, Windows, eager mode, base level `-O1`: no swap sites are made there (Design 9).

---

## Depends on / provides

**Depends on:**

| from | what this phase uses |
|---|---|
| 02 | `UnitRequest`, `hotUnitRequestFor`, `LazyUnitNames`, `hotObjectRefusal`, `memberAbiSignature`, the key guards, `eco-native-lower-check --hot-all` (verified) |
| 03 | `publishHot` and its order, `StubBlock::redirect`, `CoreSync::beforeRedirect` (`membarrier`), the publication hooks (verified) |
| 05 | the monitor, `hot.csv`, `HotLog::tailColumns` (verified) |
| 06 | `TierState`, `tierEligible`, `lowerHot`, `publishHotUnit`, `tierZeroAbiStable_`, the test build (`EcoTierTesting.h`, `eco-run-tiertest`, sync and drain modes), `LazyTotals`, the `tier` rows (verified) |
| 6.5 | the counter page as the model of an engine page (`CounterPage`, `EcoLazyEngine.cpp:1151-1166`), the keyed request field `counting` as the model of a keyed form, `count-loops`, the combined detectors, the harness `benchmarks/eco-run-tiering-detect/` and its programs `LongCalls` and `ShortCalls` (verified) |
| 07 | tier-1 objects in the unit cache **(07)**; see "Requires of 07/08" |
| 08 | tier-1 objects in the perf map, jitdump, gdb and the crash report's code map **(08)**; see "Requires of 07/08" |

**Provides** (all are removed if swapping is not kept, "Removal"):

| name | meaning | where |
|---|---|---|
| `eco::LoopSwap { None, Sites, Entries }` | what a request asks for: swap sites (tier 0) or loop entries (tier 1) | `runtime/src/codegen/EcoObjectLowering.h` |
| `eco::kLoopEntryPrefix` = `"__eco_loop."`, `eco::kSwapWordPrefix` = `"__eco_swap."`, `eco::kSwapAreaName` = `"__eco_swap_area"` | symbol names | the same header |
| `UnitRequest::loopSwap` (sixth field, default `None`; **keyed**, a key line only when it is not `None`), `LazyUnitNames::loopSwap` | the form, for the key and for the backend | `EcoUnitLowering.h`, `EcoBackend.h` |
| `eco::LoopSwapPlan`, `eco::planLoopSwaps(const llvm::Function &)`, `eco::addLoopSwapSites`, `eco::addLoopEntries` | which loops are admitted and with which live-ins; the two IR transformations | new `runtime/src/codegen/EcoLoopSwap.{h,cpp}` |
| `LoweredUnit::swap` (`LoopSwapFacts { digest, sites }`; an output) | what a lowering made, for the engine's check | `EcoUnitLowering.h` |
| `eco::jit::SwapPage` | the transfer area and the per-unit swap words | new `runtime/src/jit/EcoLoopSwapPage.{h,cpp}` (LLVM-free header) |
| `eco::jit::TierSwap { Off, Check, On, Only }`, `tierSwapName`, `parseTierSwap`; `kTierSwapAreaWords` = 32, `kTierSwapMaxLoops` = 4 (*provisional*, L2's census) | the mode; the two limits | `EcoTiering.h` |
| `LoadOptions::tierSwap`, `LazyEngineOptions::tierSwap` | plain fields; no shipped host sets them | `EcoProgramLoader.h`, `EcoLazyEngine.h` |
| `LazyTotals::{tierSwapSites, tierSwapUnits, tierSwapRefused, tierSwaps}` | sites linked, units armed, units refused, transfers taken | `EcoUnitScheduler.h` |
| `ECO_RUN_TIER_TEST_SWAP=off\|check\|on\|only` | read only by the test hosts | `EcoTierTesting.h` |
| `eco-native-lower-check --swap-census`, `--swap-sites`, `--loop-entries` | the census of loops; dumps of tier-0 objects with sites and tier-1 objects with entries | `EcoNativeLowerCheck.cpp` |
| `events.csv` first-line pair `tier_swap=<mode>` (only when not `off`); appended pairs `swap_sites=<n> swap=<armed\|none\|refused>` on `tier` rows; `hot.csv` tail column `swaps` (only when not `off`) | unit log | `EcoLazyEngine.cpp` |
| CGEN_109 `JitLoopSwap`, HEAP_107 `JitLoopSwapTransfer` | new invariant rows | `design_docs/invariants.csv` |
| `benchmarks/eco-run-tiering-swap/` | `results.md`, `runs.csv`, `src/OneLongCall.elm`; rows added to 6.5's `detect-run.py` if it fits, else `swap-run.py` | |

---

## Evidence: which loops exist, and what a loop header's state is

This section answers the question the design depends on. Every statement is from the code or
from an existing artifact.

### 1. The front end makes every Elm loop an `scf.while`, never a joinpoint

- A top-level self-tail-recursive function is compiled by `TailRec.compileTailFuncToWhile`
  (`compiler/src/Compiler/GenerateMlir/Functions.elm:1634`). Each tail call becomes one more
  iteration (`TailRec.elm:1-33`).
- A local tail-recursive definition (`MonoTailDef`) is lifted to a function of its own with
  `tailRecSelf = Just name` (`Expr.elm:5631-5711`) and compiled by the same function
  (`Lambdas.elm:356`). Its captured values are **extra function arguments that stay outside the
  loop state** and are read inside the loop (`Lambdas.elm:274`: "Captures stay function arguments
  outside the loop state; scf.while is not isolated from above"). When the body names itself, a
  closure of the function is built with `eco.papCreate` before the loop and is also read inside it
  (`Lambdas.elm:276-353`).
- **No `eco.joinpoint` is ever emitted.** `Expr.elm:4885-4900`: "No `eco.joinpoint` is ever
  emitted, so an `eco.jump` built here would have nothing to target"; a tail call outside a loop is
  a compiler crash. `eco.joinpoint` survives only in hand-written test MLIR; the runtime still
  lowers it (`JoinpointToScfWhilePattern`, `runtime/src/codegen/Passes/EcoControlFlowToSCF.cpp:971`;
  `JoinpointOpLowering`, `Passes/EcoToLLVMControlFlow.cpp:1176`).
- **No self tail call is ever compiled as a call.** `eco.call` has a `musttail` attribute
  (`dialect/Ops.td:1123-1145`), but no file under `compiler/src` sets it and no `EcoToLLVM*.cpp`
  reads it. No eco function is entered by a tail call today.
- The front end makes other `scf.while` loops inside ordinary functions: span loops
  (`SpanEmit.elm:217-268`) and the Bytes fusion loops (`BytesFusion/Emit.elm:631, 1097, 2616,
  2812`).

### 2. The state of a tail-recursion loop is not the function's parameters

`TailRec.elm:241-245`: the loop state is `flatParamTypes ++ [ I1 ] ++ resultSlots`, initialised
with `paramInitVars ++ [ doneInitVar ] ++ resInitVars`. That is:

- one slot per parameter, **or several per parameter**: a *scalar-split* parameter (a tuple or a
  single-constructor value, when `aggPromote` is on) is carried as one slot per field
  (`TailRec.elm:35-45, 96-126`), projected from the argument before the loop
  (`emitEntrySlotProjections`, `:220-230`);
- a *done* flag (`i1`), false while the loop continues;
- one or more *result slots* (`:194-200`).

The before-region tests the done flag (`buildBeforeRegion`, `:301-340`) and is the loop header.
The after-region computes one step and yields the whole next state (`buildAfterRegion`,
`:356-391`). So **every iteration, including the last one, passes the back edge**: on the last
one the done flag is true and the result slots are set.

### 3. Passes of the runtime change the loop state again, and make loops of their own

All of these run in the one whole-program MLIR pipeline (`EcoPipeline.cpp:131-204`):

- `EcoListCursor` rewrites an `scf.while` that walks a chunked list so that it carries a cursor:
  the list argument becomes a spine node and **one `i64` index is added per walked list and per
  escape slot** (`Passes/EcoListCursor.cpp:1-12, 559`). The position can be turned back into a
  list value only by `eco_list_pos_view`, which may allocate (`:22-24`).
- `EcoListTemplate` (phase 1) rewrites a loop that builds a list by prepending: each prepend
  becomes a push onto the runtime's list scratch stack, a mark is taken **before** the loop and
  `eco_scratch_finish` is called **after** it (`Passes/EcoListTemplate.cpp:30-39`; HEAP_040). The
  mark is a value defined before the loop and used after it.
- `EcoSpanTemplate` expands each JsArray callback op (`eco.array.map`, `indexed_map`,
  `initialize`, `foldl`, `foldr`) into an `scf.for` inside the calling function, with the result
  builder, the accumulator and the **resolved array bases** as iteration arguments
  (`Passes/EcoSpanTemplate.cpp:1-27, 212, 238, 259`; SPAN_007). It makes `scf.for` loops at five
  more places (`:1093, 1132, 1236, 1488, 1491`). These are loops in the middle of functions that
  do other work before and after.
- `EcoTailConversions` lowers every `scf` op to branches with the upstream patterns
  (`Passes/EcoTailConversions.cpp:87, 163`): the before-region's block becomes the header, its
  block arguments become the header's phis, and the after-region's last block is the one latch.
- The backend expands marker calls into inline code before RS4GC
  (`EcoBackend.cpp:5498-5565`: tag reads, list projections, cursor steps, inline allocation, string
  and equality fast paths). **UNVERIFIED** which of these make cycles; `addUnitCounters` would count
  such a cycle's latch today.
- RS4GC then adds a relocation of every GC pointer that is live across a call, which turns each
  such value that is live around the loop (a capture, a hoisted local) into one more header phi.

### 4. What this looks like in `-O0` code (an existing object)

`List_foldl_$_151` from phase 6.5's counted Bench dump
(`/tmp/ecorun/tier-build/step06x5/c3/c-loops-1/unit-45.o`, disassembled read-only with
`llvm-objdump`): the function has three parameters and a frame of `0x208` (520) bytes. Its loop
header is at `+0x221`. Its one latch is at `+0x647`: the three counter instructions of CGEN_108,
then **seven** stores of the next state to stack slots `0x164(%rsp)` to `0x190(%rsp)`, then
`jmp 0x221`. Seven state values against three parameters.

In the LLVM IR the back edge is the branch from the latch to the header, and the next state is
the incoming values of the header's phis on that edge. `addUnitCounters` already finds every
latch with `LoopInfo` (`EcoBackend.cpp:1054-1066`), after RS4GC and after the optimiser
(`:5890-5906`).

### 5. Both tiers start from the same IR

CGEN_106: "The JIT runs the whole-program MLIR pipeline closed world once and then never changes
the LLVM-dialect module". A tier-0 and a tier-1 unit module are both cloned from that module with
`buildUnitModuleFor` (`EcoUnitLowering.cpp:222-242`); CGEN_107: "Translation has no level and the
owned definitions of the two" modules are the same except for function attributes (the solo
stamp). `lowerUnitModule` translates and then records each member's ABI "before any pass of the
backend ran" (`EcoUnitLowering.cpp:377-384`). So **the translated IR of an owned function is the
same in the tier-0 and the tier-1 lowering**: the same loops, the same values.

### 6. Facts about calls, GC and threads that the design uses

- Every eco function has LLVM's default C calling convention: nothing under
  `runtime/src/codegen` sets one on a function (the only `setCallingConv` copies a body's
  convention to its stub, `EcoBackend.cpp:988`). `memberAbiSignature` records the convention
  (`EcoUnitLowering.cpp:124-162`). The GC strategy is `eco-gc` (`Passes/EcoToLLVM.cpp:734`).
- "There is no write barrier and no safepoint poll" (`EcoBackend.cpp:4004`). A collection can
  start only at a call that RS4GC made a statepoint.
- A call whose site carries the attribute `gc-leaf-function` is not made a statepoint; eco already
  relies on that (`checkStampedBodies` uses `llvm::callsGCLeafFunction`, `EcoBackend.cpp:1238-1262`;
  slot calls keep the attribute, CGEN_106).
- The GC walks JIT frames by frame record and needs a stack-map record only for a frame whose
  return address is in JIT code (HEAP_101). A frame that no longer exists needs nothing.
- **One mutator per process** (HEAP_007, enforced): only one thread ever runs program code. This
  settles the item phase 6.5 left UNVERIFIED.
- Generated code has no landing pads (`EcoBackend.cpp:4032`: "EH: defensive, should not occur").
- **Checked on a 30-line scratch IR file** with the toolchain's own `opt` and `llc` (LLVM
  24.0.0git, `/opt/llvm-mlir/bin`; files in `/tmp/ecorun/tier-build/plan08x5/`): a function with
  `"frame-pointer"="all"` and a statepoint strategy, a loop, and on its latch a volatile load, a
  test, and a block that stores two values to a global area and makes an indirect `musttail` call
  of the function's own type with the call-site attribute `gc-leaf-function`.
  1. `opt -passes=rewrite-statepoints-for-gc` leaves the `musttail` call alone and rewrites its
     operands and the stored values to their relocated forms.
  2. **Without the call-site attribute RS4GC wraps the call in a `musttail` statepoint and the
     module fails verification** ("cannot guarantee tail call due to mismatched varargs"). The
     attribute is required.
  3. `llc -O0` emits for the transfer: the stores, `addq $96, %rsp`, `popq %rbp`,
     `jmpq *%rax  # TAILCALL`. **The frame is popped before the jump at `-O0`.**
  4. The check on the latch is `movq word, %rsi`, `cmpq $0, %rsi`, `je header`, plus one spill of
     the loaded value because the scratch file reuses it in the cold block.

  This is LLVM's behaviour on a hand-written file, not eco's backend with `eco-gc`: L4 repeats it
  on real units.

**Conclusion.** The header's live state is more than the parameters and more than the loop's own
arguments: it is the loop-carried slots (possibly several per parameter, a done flag, result
slots, cursor indices, resolved bases), plus every value defined before the loop and used in or
after it (captures, a self closure, a scratch-stack mark), and after RS4GC their relocated forms.
Calling the ordinary tier-1 body with "the current arguments" is therefore not possible in
general, and for a list-template loop it would be wrong (a second mark would be taken and the
first one's pushes lost).

---

## Design

### 1. The options, and the recommendation

**Recommended: (A2) re-entry by tail call into a per-loop tier-1 entry, planned on the translated
IR.** Both lowerings run one pure function, `planLoopSwaps`, on the translated IR of each owned
function. It is the same IR in both (Evidence 5), so both get the same loops, numbered the same,
with the same ordered live-in list. The tier-0 lowering adds a swap site on each admitted back
edge. The tier-1 lowering adds a loop entry per admitted loop. Nothing is reconstructed: the swap
site passes exactly the values the loop header needs, and the loop entry is the same IR from the
header on, compiled at `-O2`.

Reasons:

- It is generic. It needs to know nothing about done flags, split parameters, cursors, scratch
  marks or span bases: they are all just live-ins. Front-end loops and template loops are treated
  alike.
- The transfer is a call that never returns to the tier-0 frame, so the GC, the unwinder and
  the crash reporter see ordinary frames only. No stack map is read or written by new code.
- It is checkable. Each lowering reports a digest of its plan; the engine arms a unit only when
  the two digests are equal.
- What is new is small in kind: one more name prefix in tier-1 objects, one engine page, one
  keyed request field.

**Rejected:**

- **(A1) Call the ordinary hot body with the current arguments.** It would need no new object
  kind. It is unsound here: the header state is not the parameters (Evidence 2-4). For a cursor
  loop the arguments would have to be rebuilt by an allocating call; for a list-template loop the
  scratch-stack mark would be taken twice. It would also restart the code before the loop (the
  self closure is built again).
- **(B) Classic OSR with frame reconstruction from stack maps.** The stack maps describe GC
  pointers at statepoints only. They do not describe integers, floats, raw bases or the done flag,
  and a back edge is not a statepoint. It would need deoptimisation-style records at every swap
  point of tier-0 code, a tier-1 frame layout the runtime can fill, and a hand-written frame
  switch. That is a large new mechanism with a new class of GC bugs, for the same result.
- **(C1) A swap site in the front end or in an MLIR pass.** The MLIR module is fixed before any
  run setting is known (CGEN_106) and is shared by both tiers; a compiler change would also need a
  bootstrap. The decision belongs to the backend of one lowering.
- **(C2) A plain call instead of a tail call** (the tier-0 frame stays under the tier-1 frame
  until the loop returns). It would lift the same-prototype rule of Design 4. Rejected: the dead
  `-O0` frame (520 bytes for `List.foldl`) stays on the stack, a recursion through looping
  functions could then be deeper than today, and backtraces would show two frames for one call.
  The stack-depth rule of this phase is "a swap never deepens the stack"; a loop that cannot be
  given a guaranteed tail call gets no swap site (Design 3).
- **(C3) One multi-entry clone per function** (one extra function that switches to the right
  header). Less code than one clone per loop. Kept as the follow-up if L8 shows the tier-1 code or
  lowering time of the per-loop form is a problem; it is not built first because per-loop clones
  can drop the code before the loop and are simpler to check.
- **(C4) Passing the live-ins as arguments of the entry.** A guaranteed tail call under the C
  calling convention needs the callee's prototype to equal the caller's (LLVM's `musttail` rule).
  Changing the convention of eco functions would change their ABI for every caller (D19, CGEN_106).
  So the entry has the function's own prototype and the other live-ins travel through the
  transfer area (Design 4).

### 2. Which units and which loops

**Units.** The engine sets `UnitRequest::loopSwap = Sites` on the tier-0 request of unit `u` when
tiering is resolved on in `create`, the mode is not `Off`, the base level is 0, and `u` is
eligible (`tierEligible`: not the data unit, not pinned, at most `kTierMaxUnitOps` ops). This is
the rule phase 6.5 uses for counters. It sets `loopSwap = Entries` on the tier-1 request
(`hotUnitRequestFor`'s result) when the mode is `On` or `Only`. Under `Check` the tier-0 objects
have sites and the tier-1 objects have no entries, so no word is ever armed: that mode measures
the cost of the check alone.

**Loops.** `planLoopSwaps(f)` builds the dominator tree and `LoopInfo` of the translated IR of
`f` and admits a loop when all of these hold. A loop that is not admitted is recorded with its
reason and gets no site and no entry; an activation in it finishes in tier 0, as today.

1. It is a natural loop. `f` is not `naked`, is not variadic, and has no `inalloca` or
   `preallocated` parameter.
2. No `alloca` is used in any block reachable from the header. (Stack memory cannot be handed
   over by value, and a tail call ends the frame that owns it. This also excludes a loop inside a
   `eco_gc_push_stack_range` region, whose pop uses the alloca after the loop.)
3. Every live-in is an integer of at most 64 bits, a `float` or `double`, a `ptr addrspace(1)`,
   or a raw `ptr`. An aggregate or a vector is refused (REP_AGG_002 already forbids an aggregate
   with a GC pointer across a block boundary).
4. Every `ptr addrspace(1)` live-in is a **base pointer**: a parameter, the result of a load or
   of a call, an embedded constant, or a phi or select of those. A pointer made by a
   `getelementptr` (a tagged word, CGEN_092) is derived; passed by value it would look like a
   base to RS4GC in the entry. Such a loop is refused.
5. The live-ins that are not parameters of `f` number at most `kTierSwapAreaWords` (32).
6. The loop is among the first `kTierSwapMaxLoops` (4) admitted loops of `f` in `LoopInfo`'s
   preorder. (Each entry is a clone of most of `f`; the cap bounds tier-1 code size.)

A raw `ptr` live-in that is not derived from an `alloca` is admitted. It is a resolved span base
or a byte cursor (SPAN_007, BFOPS_039), valid at the header by the loop's own rules, and the
transfer contains no collection (Design 5).

Loops that the backend's marker expansions make later are never seen by `planLoopSwaps`, because
it runs on the translated IR. They keep their latch counters under `count-loops`.

**How many loops rules 2 and 4 refuse is UNKNOWN.** Closure calls through an arguments array and
tagged constructors may be common. L2 builds a census before any code depends on the rules
(`--swap-census`: per program, loops found, admitted, and refused by reason, with the live-in
count distribution) and runs it on Bench, HttpEcho and the compiler. If more than a quarter of the
loops of the hot units (00's hot lists on the compiler; the sampler's `hot.csv` on Bench) are
refused by one rule, L2 widens that rule before L3, with a test: for rule 2, an alloca all of
whose uses are stores and call arguments inside one block; for rule 4, passing the base and
re-applying the offset in the entry.

**The plan's digest.** For each admitted loop: the function's public name, its translated
function type, the loop number `k`, the header's index in the function's block order, the latch
indices, and the ordered live-in list (for each: parameter index or instruction index within the
function, and its type). Plus the block and instruction counts of each function with a loop.
`LoopSwapFacts::digest` is a 64-bit hash of that text; `sites` lists `(member, k, live-ins)` in
unit order. A site's index in that list is its **site number** `K`.

### 3. The swap site (tier 0)

`addLoopSwapSites(module, names)` runs in `lowerUnitModule` right after the translated ABI is
recorded and before `runEcoBackend` (between `EcoUnitLowering.cpp:384` and `:423`), only for
`loopSwap == Sites`. For
each admitted loop it splits each back edge and adds:

```
latch:                                   ; as before
  %w = load volatile ptr, ptr @__eco_swap.<head>, align 8
  %armed = icmp ne ptr %w, null
  br i1 %armed, label %swap.K, label %header      ; branch weights: never taken

swap.K:                                  ; cold
  ; transfers word: one more transfer of this unit (plain load, add, store)
  store <live-in 0>, ptr @__eco_swap_area            ; typed stores, slot i at 8*i
  store <live-in 1>, ptr getelementptr (i64, ptr @__eco_swap_area, i64 1)
  ...
  %t = load volatile ptr, ptr @__eco_swap.<head>     ; again: the check's value need not live on
  %e = load ptr, ptr getelementptr (ptr, ptr %t, i64 K)
  %r = musttail call <f's type> %e(<f's parameters that are live-ins>, poison ...) "gc-leaf-function"
  ret <f's return type> %r
```

- The value stored for a header phi is its incoming value on that back edge.
- A parameter of `f` that is a live-in (a capture, the `sret` slot) is passed in its own
  position. Every other parameter is passed as `poison`: the entry never reads it, and passing
  the real value would keep it live, and relocated, across every call of the loop.
- The loads of the word are `volatile`, as the slot loads are (CGEN_106), so no pass moves them.
- `@__eco_swap.<head>` and `@__eco_swap_area` are external, hidden, `dso_local` declarations. The
  object defines no data. Its only new undefined symbols are these two.
- Everything after this point is the ordinary backend: the marker expansions, RS4GC, the
  optimiser (nothing at `-O0`), the renaming, the call forms, the counters. RS4GC rewrites the
  stored values and the call's operands to their relocated forms by itself (Evidence 6).
- After the backend, `lowerUnitModule` checks that every swap call is still `musttail`, still
  carries the attribute and is followed by its `ret`; a failure is a lowering error naming
  CGEN_109. The x86-64 backend ends the lowering with a fatal error if it cannot make a `musttail`
  call a jump, so a tier-0 object with sites that was emitted has the jumps.

**The cost on the hot path** is one load of a word that nobody writes until the unit is
published, a compare and a branch: three instructions at `-O0` by the scratch check, with no
store. A latch counter of CGEN_108 is three instructions with a store to a word that changes on
every iteration. The check is expected to cost less than a latch counter; L8 measures it
(`check` rows). Neighbouring units' words share a cache line, but nothing writes the line on the
hot path.

**Why not test the counter's low bits first** (take the load only every N iterations). It saves
the load, not the branch, and it exists only where a counter does: a unit detected by the
sampler has no counter, and this phase must work without one. It is kept as the conditional
sub-step L9, built only if L8's `check` rows read worse than their base by the fixed rule.

**Where a tail call cannot be guaranteed.** There is no fallback to a plain call. Admission rule 1
excludes the prototypes `musttail` cannot forward; a loop that fails any rule has no site. Other
targets never have sites (Design 9).

### 4. The loop entry (tier 1) and the transfer area

`addLoopEntries(module, names)` runs at the same point of the tier-1 lowering, only for
`loopSwap == Entries`. For each admitted loop `k` of owned function `f` it clones `f` as
`__eco_loop.<k>.<f>` (external, hidden, **the same function type, calling convention, GC strategy
and attributes as `f`**, so a function stamped `gc-leaf-function` has stamped entries) and
replaces the clone's entry block:

```
entry:
  %v0 = load <type 0>, ptr @__eco_swap_area
  %v1 = load <type 1>, ptr getelementptr (i64, ptr @__eco_swap_area, i64 1)
  ...
  br label %header
```

Each use of a live-in in the clone is replaced by the loaded value or by the parameter; the
header's phis take the loaded values on the edge from the new entry block and lose the edges from
blocks that are now unreachable; unreachable blocks are deleted. The clone then goes through the
whole backend as any body does: RS4GC (a loaded `ptr addrspace(1)` is a base pointer), `-O2`, and
emission. Direct calls of owned functions inside it become calls of `__eco_hot.` bodies by the
existing renaming.

An entry of an inner loop makes the enclosing loop irreducible in that clone (two ways in). LLVM
compiles that correctly and optimises the outer loop less; the inner loop, which is why the
activation is hot, stays a natural loop.

**A tier-1 object with entries** defines the bodies `__eco_hot.<n>` and the entries
`__eco_loop.<k>.<n>` and nothing else, and references `__eco_swap_area`. `LoweredUnit::bodies`
lists the members' bodies first (as today) and the entries after them. `hotObjectRefusal` is
given that whole list. The ABI check (`memberAbiSignature`) is applied to each entry against its
function's translated ABI; an entry whose ABI changed makes the lowering not `abiStable`, and such
an object is never linked (CGEN_107). **Tier-1 code carries no counter and no swap check**
(CGEN_108 extended): `lowerUnitModule` refuses `Sites` with the hot prefix, `Entries` with the
lazy prefix, and any form for the data unit, before translation.

**The swap page.** `SwapPage::create(slab, units)` takes pages with `CodeSlab::allocate` in
`start()`, after the stub block and the counter page and before any unit is linked, as
`CounterPage` does (`EcoLazyEngine.cpp:1151`). Layout: the transfer area
(`kTierSwapAreaWords` x 8 bytes) first, then 16 bytes per unit: the swap word and the transfers
word. The compiler has 74,818 units: about 1.2 MB. The engine defines `__eco_swap_area` and one
`__eco_swap.<head public name>` per unit with sites as absolute symbols (`defineAbsolute`, not
callable). The page is in the slab so that code reaches it PC-relative; it is readable and
writable for ever, is never re-protected by a link (HEAP_105: "pages holding data are never
re-protected"), is one `objects.csv` row of kind `swap`, and is not a GC root.

**The swap table** of a unit is an array of entry addresses indexed by site number, allocated by
the engine at the unit's tier-1 publication and freed only in `~LazyEngine`, after the slab's
ranges are removed. Tier-0 code may read it for the rest of the run.

### 5. Why the transfer is safe for the GC

- **No collection can start between the first store into the transfer area and the last load out
  of it.** Between them the mutator runs: the remaining stores, two loads, the tier-0 epilogue, one
  indirect jump, the entry's prologue and the loads. None is a call. There is no safepoint poll
  (Evidence 6), and a collection starts only at a statepoint call of the mutator. **UNVERIFIED:**
  that no collector action can need the mutator's roots while the mutator is between statepoints.
  L0 reads `test/tla/README.md` and the handshake code under `runtime/src/allocator/` (read only)
  and records the answer; if a collector could scan a running mutator, the transfer area would have
  to be a root range and this design changes before L5.
- **The area needs no root registration** for that reason, and holds stale values afterwards
  that nothing reads.
- **The tier-0 frame needs no stack-map record for the swap call**: it does not exist while the
  callee runs. The call site's `gc-leaf-function` attribute is what tells RS4GC so. This is the
  one place where the attribute does not mean "the callee cannot collect": the entry may collect,
  in its own frame, with its own records. HEAP_107 states the exception, and the gc-leaf ledger
  never sees the call (it has no declared callee).
- **A function stamped `gc-leaf-function`** may be called without a statepoint by other units.
  Its entries are clones with the same stamp, checked by the same `checkStampedBodies` and
  "statepoint after RS4GC" checks, so a transfer out of a stamped function lands in code that
  cannot collect. The tier-1 gc-leaf report then holds the entries as definitions;
  `GcLeafLedger::checkRelower` is extended to compare an entry's stamp with its function's tier-0
  stamp, and `commitRelower` still commits leaf declarations only.
- **Derived pointers and raw bases**: admission rules 3 and 4.
- **Heap rules**: the transfer allocates nothing and writes no heap object. HEAP_031 (stores only
  into fresh objects) and HEAP_011 are not touched. The list scratch stack is runtime state keyed
  by a mark, which is an ordinary live-in.
- **One mutator** (HEAP_007): one transfer area per process is enough. No thread-local access is
  needed, so no TLS form and no runtime call is added.

### 6. Publication and thread safety

`publishHot` (03) publishes in this order: link (relocation, unwind registration, instruction
cache, stack-map section), listeners, ledger commit, body addresses, publication hooks,
`membarrier(SYNC_CORE)`, then one release store per slot (`EcoLazyEngine.cpp:1740-1758`). This
phase adds:

- **Before the link** (a refusal leaves everything unchanged): when the lowered unit has entries,
  its `swap` facts are compared with the facts recorded at the unit's tier-0 publication. Equal
  digests and equal site lists: the unit will be armed. Otherwise the object is still published
  as today, its entries are dead code, the unit counts in `tierSwapRefused`, and `--verbose`
  prints one line. A tier-1 object with entries for a unit whose tier-0 object has no sites, or
  the reverse, is the same case.
- **With the body addresses**: the entries' addresses are found and written into a new swap
  table.
- **After the slot stores**: one release store of the table's address into the unit's swap word.
  Nothing after it can fail.

The mutator reads the word with a plain load. It sees 0, or the address of a table that was
complete before the store, of code that was linked, registered with the unwinder and the stack
maps, and passed by `membarrier` before the store. That is the argument that makes a slot
redirect sound (HEAP_105), applied to one more word written by the same thread at the same point.
The word goes from 0 to one value once and never changes again, so the site's second load cannot
see 0. A unit that is abandoned or cancelled never gets its word written.

Under the mode `Only` (test hosts, Design 8) the slot stores are skipped and the word is still
written.

### 7. D19, the cache and determinism

- **D19.** A unit whose tier-0 lowering is not `abiStable` is never tiered, so it is never armed.
  A swap call's type is the function's translated type; `abiStable` on the tier-0 side says the
  body kept that type, and on the tier-1 side the check now covers entries (Design 4). So caller
  and callee of every transfer have the translated ABI.
- **Keys.** `appendUnitRequestKey` writes `loopSwap=sites` or `loopSwap=entries` only when the
  field is not `None`, as it does for `bodyPrefix` and `counting`. Field counts become
  `UnitRequest` 6 and `LazyUnitNames` 6 (`EcoUnitLoweringKey.cpp:29, 64`). Keys and objects of
  requests without the field are unchanged. A tier-0 object with sites and one without never
  share an entry; neither do a tier-1 object with entries and one without (unlike the detector
  setting, which leaves tier-1 entries shared). The engine key is unchanged. The switch is an
  `ECO_RUN_*` name and never keyed (JITC_002); it selects requests, and requests are keyed.
- **Facts.** The engine needs a cached object's `LoweredUnit::swap`. `encodeUnitFacts` writes six
  sections (`runtime/src/jit/EcoUnitDigest.cpp:130-143`). This phase adds a seventh, `swap`,
  written only when the facts are not empty and accepted by the decoder only as an optional last
  section. Entries without it decode as before, so no existing entry is invalidated, and an entry
  with it exists only under a `loopSwap=` key. **UNVERIFIED** that the decoder's strictness allows
  this without a format-version change; if not, L5 carries the digest and the site count in the
  swap word's symbol name (which is in the facts' external names) and the entries' names in
  `bodies`, and changes no format.
- **Determinism.** Program output does not depend on whether or when a transfer happens: the
  entry is the same IR continued from the same state, and tiering already relies on `-O0` and
  `-O2` code computing the same results. Objects are deterministic for a given request (L3 and L4
  check two tool runs). When a transfer happens depends on timing, as a tier-up does. Tier-0
  objects with sites differ from untiered ones, so under `sample` with swapping the sampler loses
  the property "tier-0 objects equal untiered ones"; every gate compares outputs only.

### 8. The switch and the test modes

`ECO_RUN_TIER_TEST_SWAP` is read by `applyTierTestEnvironment` (`EcoTierTesting.h`, test hosts
only) and sets the plain field `LoadOptions::tierSwap`. The engine stays macro-free (index 3.8).

| value | tier-0 objects | tier-1 objects | slots | use |
|---|---|---|---|---|
| `off` (default) | as today | as today | redirected | everything unchanged |
| `check` | sites | no entries | redirected | the cost of the check; nothing is ever armed |
| `on` | sites | entries | redirected | the feature |
| `only` | sites | entries | **not redirected** | tests: needs `ECO_RUN_TIER_TEST_SYNC=1` and forced mode; the tier-1 object is linked inside the unit's first demand pause and its word is armed, but calls still enter tier-0 bodies, so every admitted loop transfers at its first back edge |

`only` is the deterministic leg: tier-1 code is reached through transfers and through nothing
else. In it `tierEntries` (which counts slot resolves) stays 0 and the host's check is on
`tierSwaps`. A value other than the four names is an error of the host. Any value with tiering
off changes nothing.

Swapping combines with every detector value of `ECO_RUN_TIER_TEST_DETECT`. Under `sample` a unit
has sites and no counters; under `count` entry counters and sites; under `count-loops` latch
counters and sites; the combined modes likewise.

**Counting transfers.** The cold block of a site adds 1 to its unit's transfers word (plain
load, add, store; tier-0 code, cold path only). The monitor's last round sums the words into
`LazyTotals::tierSwaps` and `hot.csv`'s `swaps` column.

### 9. Platforms, levels, tools

- **Linux x86-64 only**, like tiering itself (`HotPublication::Platform`).
- **Base level 0 only.** At base `-O1` the optimiser would run over the sites (a volatile load
  and one more loop exit on every latch). Tiered legs run at `-O0` (R-B14). At another base level
  the form stays `None` and `--verbose` says `swap: off (level)`.
- **Unwinder and crash reports.** Entries are functions of a tier-1 object: their unwind data,
  stack maps and code-map symbols are registered by the same link as the bodies'. After a transfer
  a backtrace shows `__eco_loop.<k>.<f>+0x.. [jit]` directly above the frame of `f`'s caller; there
  is no `__eco_body.<f>` frame, because that frame is gone. A crash between the frame pop and the
  jump is described by the compiler's own unwind rows for the epilogue.
- **Exceptions and aborts.** Generated code has no landing pads. A C++ exception that crosses
  JIT frames after a transfer unwinds through the entry's registered FDE like any body's.
- **Sampler.** `UnitCodeIndex` gets the tier-1 object's whole code range from the publication
  hook, so samples in entries count as tier-1 time of the unit.
- **Perf map, jitdump, gdb.** The listeners take every named code symbol of an object (08), so
  entries appear under their raw names.

### 10. Measurement protocol

**Rules.** Index Part 5's measurement rules and the build brief: one timed run at a time, started
only when the 1-minute load is below 1.5, no idle waits (R-B8), the load recorded beside each
figure, `ulimit -c 0`, no build or test beside a run. One binary for every row
(`eco-run-tiertest`), `--no-cache`, `ECO_RUN_UNIT_LOG` set in every row. Every row's output is
checked (the self-build writes the fixed point; Bench digests against an untiered run of the same
binary); a mismatch stops the session and is a correctness blocker. Scratch under
`/tmp/ecorun/tier-build/step08x5/`; small result files under `benchmarks/eco-run-tiering-swap/`;
nothing under `local-dev/`.

**Workloads.**

| id | workload | kind |
|---|---|---|
| W1 | optimized self-compile (pinned `compiler.mlir`, the command of step 02's report) | long |
| W2 | dev self-compile (`compiler-dev.mlir`; the index's dev-mode exception) | long |
| W3 | the compiler building Hello | short |
| W4 | Bench jit-core, all 26 workloads; the primary figure is the geomean of the held-out half (09 Design 1's split), with the tuning half's and the whole list's beside it, and a per-workload table | steady state |
| W5 | Bench `json=25000 --warmup 262 --runs 10`, median timed run | steady state |
| W6a | `LongCalls` (6.5's separator: one loop of about 1 s at `-O0`, called 8 times) | separator, few long calls |
| W6b | `ShortCalls` (6.5's; many small functions) | control for the check's cost on small-call code |
| W7 | `OneLongCall` (new: one tail-recursive loop called once, about 8 s at `-O0`; without swapping no detector can move it out of tier 0) | separator, one call |

In W4's per-workload table four workloads are read by name, each with its transfers count and
the tier-1 share of its sampled time: `array-map-captured` (its loop is a span template inside
the caller; it stays about 1.6 x `-O2` after tier-up, unexplained), `dc-list-mapn` (its hot
function is above the ops cap: a control, no change expected), `list-fold` and `kernel-callbacks`
(6.5's separators W6c and W6d).

**Rows** (base level `-O0` except `off-O2`):

| row | setting |
|---|---|
| `off-O0`, `off-O2` | `--tier=off` at each level |
| `sample`, `sample+swap` | detector `sample`; swap `off`, `on` |
| `count-loops`, `count-loops+swap` | detector `count-loops`; swap `off`, `on` |
| `sample+check`, `count-loops+check` | swap `check`: sites in every eligible unit, never armed, tiering otherwise as the base row |
| `sample-only`, `sample-only+check` | theta one hour, so nothing tiers and all code stays tier 0; swap `off`, `check`. Their difference is the upper bound of the check's cost |
| `both-loops`, `both-loops+swap` | the combined detector; secondary, W1 and W4 only |

**Repeats and spread.** As phase 6.5: at least 3 passes; a pass runs every row of a workload once
and the order rotates by two positions per pass. Per arm: every run, the median, and the spread
`s = (max - min) / median`. If an arm's spread is above 3 %, two more whole passes are taken for
that workload (5 at most). No run is dropped. A difference between two arms counts only if it is
larger than `n = max(1 %, 2 x the larger spread)`; inside `n` it is "no different". 4 CPUs: W1 and
W3, rows `off-O0`, `sample`, `sample+swap` under `taskset -c 0-3`, 3 passes, reported.

**Metrics.** Wall, user + sys CPU and peak RSS (`/usr/bin/time -v`); units tiered and tier
lowering time (as 6.5, from `events.csv`); transfers, units armed and refused, sites linked
(`LazyTotals`, `hot.csv`); the tier-1 share of sampled time per unit (`hot.csv` `tier1_s`, sample
rows); code size (tier-0 text with and without sites, tier-1 text with and without entries, from
the tool's dumps and `objects.csv`); the check's instructions and bytes from L4's disassembly.

**The verdict, fixed now.** For each detector `D` in {`sample`, `count-loops`}:
`d = (D+swap) / D - 1` per workload, with the readings **better** (`d < -n`), **worse**
(`d > +n`), **no different**.

- **Swapping is better under D** if it is better on at least one of W1, W3, W4, W5 and worse on
  none of them.
- **Swapping is worse under D** if it is worse on any of W1, W3, W4, W5 and better on none.
- **Mixed** if it is better on some and worse on others; both sides are stated.
- **No different** otherwise.

W1, W3, W4 and W5 are the optimized-mode rows that enter 6.5's rule, so the two records read
alike. W2, the separators and the 4-CPU rows are reported and do not enter the word. Three flags
are reported beside the word, each yes or no:

- **"long loops leave tier 0"**: yes if `D+swap` is better than `D` on W6a and on W7 and every
  such run has at least one transfer.
- **"the check costs"**: yes if `sample-only+check` is worse than `sample-only` on any of W1, W3,
  W4, or W6b. If yes, L9 is built and its rows are added.
- **"entries cost"**: yes if tier lowering time or tier-1 text under `sample+swap` is more than
  1.5 x that of `sample` on W1.

**Expectation, stated as such and not as a result:** W6a ran 8.57 s untiered and 5.60 s under
`sample` (6.5), because calls already running stayed in `-O0` code. If every call ran tier-1 code
from shortly after detection, 8.57 s / 2.09 (step 00's `-O0` to `-O2` ratio) gives about 4.1 s
plus the detection lag. On W1 the gain is unknown: 00's `late_share` and 6.5's lag figures suggest
it is small.

---

## Implementation steps

Tests first, seen failing where they test new behaviour. Each test command runs once, output to
`/tmp/ecorun/tier-build/step08x5/<name>.txt`. Read `design_docs/invariants.csv` (REP_LLVM_001-002,
REP_AGG_002, HEAP_007, 011, 031, 040, 100-106, CGEN_072, 073, 092, 103, 106-108, JITC_001-003,
SYS_011, SYS_014) before L1. Each sub-step leaves the tree building and its targeted tests green
with the switch at `off`.

- **L0. Re-check against the as-built code.** Read 07's and 08's step reports and the landed
  cache and tooling code. Fill a table "Requires 1-7: met / done in L1" into "As built". Re-find
  every file:line of "Evidence". Answer Design 5's UNVERIFIED item about the collector from
  `test/tla/README.md` and the allocator's handshake (read only). Record the phase-start hashes
  (`t0-hash.sh`, `aot-hash.sh`) and rerun the tier legs once. *Tests:* none new; the existing
  legs.
- **L1. Request and key** (and whatever "Requires" items L0 found missing, as a refactor with the
  existing tests unchanged). `LoopSwap`, the three name constants, `UnitRequest::loopSwap`,
  `LazyUnitNames::loopSwap`, the key line, the field counts, `lowerUnitModule`'s refusals.
  *Tests:* `EcoUnitDigestTest` `LoopSwapRequestKey` (a line exactly when set; `sites` and
  `entries` give different keys; combined with `counting=` both lines are present),
  `Tier0RequestLinesUnchanged` unchanged, `KeyFieldCounts`; `JitSwap/RefusedRequests`.
- **L2. The loop plan and the census.** `planLoopSwaps`, the digest, `--swap-census`. No object
  changes. Run the census on Bench, HttpEcho and the pinned compiler MLIR; record the table; apply
  Design 2's widening rule if it fires; set `kTierSwapMaxLoops` and `kTierSwapAreaWords` from the
  distributions. *Tests* (`test/jit/JitSwapTest.cpp`, suite `JitSwap`, on IR fixtures built in the
  test): `PlanTailLoop` (a loop of the `scf.while` shape: one site, the expected live-ins in
  order), `PlanCapturesAndMark` (a parameter and a value defined before the loop are live-ins),
  `PlanNested` (two loops, preorder numbers), `PlanRefusals` (one fixture per rule 1-6, each with
  its reason), `PlanIgnoresAttributes` (a solo-stamped copy gives the same digest),
  `PlanDeterministic`.
- **L3. Loop entries.** `addLoopEntries`, `LoweredUnit::swap`, the extended `hotObjectRefusal`
  call and ABI check, the `checkRelower` rule, `--hot-all --loop-entries`. *Tests:*
  `EntryObject` (the object defines exactly the bodies and the entries; `bodies` order; references
  `__eco_swap_area`; `abiStable`), `EntryStampedLeaf` (a stamped function's entry is stamped and
  holds no statepoint), `EntryAbiChangedRefused`, `EntriesOnlyWhenAsked` (with `None` the tier-1
  object is byte-equal to today's; two lowerings with `Entries` are byte-equal),
  `EntryGcReport`. Gate: tier-1 dumps of Bench and HttpEcho with entries, deterministic across two
  tool runs; total text recorded.
- **L4. Swap sites.** `addLoopSwapSites`, the post-backend check, `--swap-sites`. Disassemble one
  function with and without sites; record the check's instructions and bytes and the transfer's
  epilogue and jump. *Tests:* `SiteObject` (the object's new undefined symbols are exactly the
  word and the area; it defines no data), `SiteIsTailCall` (in the lowered module every swap call
  is `musttail`, has the attribute and is followed by `ret`; the object's stack-map section has
  the same number of records as without sites), `SiteGcReportUnchanged`, `SitesOnlyWhenAsked`
  (with `None` byte-equal to today's), `SiteAndEntryDigestsEqual` (the tier-0 and the tier-1
  lowering of each fixture unit report equal `swap` facts), `SitesWithCounters` (both forms on one
  latch). Gate: tier-0 hashes with the switch off equal to L0's; the sited set of Bench
  deterministic; text recorded.
- **L5. The engine.** `SwapPage`; the absolute symbols; the external-name rule in
  `linkAndPublish` (a unit may name only its own word and the area, and only when its request has
  sites) and in `publishHot` (the area, only with entries); the tier-0 facts kept per unit; the
  comparison, the table and the word store in `publishHot`; the facts section; the totals; the
  unit-log additions; `TierSwap` and the option fields; the `Only` mode's skipped slot stores.
  *Tests:* `SwapPage` (layout; pages stay read-write and never `code` after `Packed` and
  `FreshPages` links), `ForeignWordRefused`, `ArmsOnEqualDigests`, `RefusesOnUnequalDigests` (a
  seam alters the tier-1 facts: the unit is published, not armed, counted), `NotArmedWhenAbandoned`,
  `CheckModeNeverArms`, `FactsRoundTrip` (encode and decode with and without the section), the
  `jit-tier-tsan` arm `swap` (the word's store against a stand-in reader; not race evidence for JIT
  code, Design 6's argument is).
- **L6. Hosts.** `EcoTierTesting.h` reads the variable; `tierTestCheck` gains the `only` rule;
  `run-eco-run-tests.sh` gains the selector `ECO_RUN_TESTS_TIER_SWAP` and its unset block the new
  name; `--verbose` lines; `benchmarks/eco-run-r14-selftest.py` gains a case with the appended
  pairs. *Tests:* `JitTier/TestEnvSelect` (the four names, a bad name, `only` without sync is an
  error).
- **L7. End-to-end tests and legs.** *Tests* (spawned process, both linkers; every wait is for a
  state and bounded by an amount of work, never by a duration):
  - `JitSwap/TransferInLongLoop`: one call of a loop function whose body calls a probe kernel; the
    loop runs until the probe reports it was called from an `__eco_loop.` entry (its return
    address is in the entry's code range), and fails if 3 x 10^8 iterations pass first. Checks
    `tierSwaps >= 1` and the exact result.
  - `JitSwap/StateCarried`: loops whose live-ins cover each admitted kind (integers of several
    widths, a double, a boxed value, a capture, a split parameter, a list cursor, a scratch-stack
    mark, a span base, an `sret` result) in mode `only`; exact results; `tierSwaps` equals the
    number of calls.
  - `JitSwap/CollectAfterTransfer`: mode `only`, tiny nursery and `ECO_GC_WALK_CHECK=1`; the loop
    allocates every iteration, so collections run in the entry's frame with live-ins that came
    through the area.
  - `JitSwap/LeafFunctionTransfer`: a stamped function called without a statepoint transfers;
    walk check on.
  - `JitSwap/StackDoesNotGrow`: a recursion of depth N through a looping function in mode `only`
    with a mutator stack sized so that N frames of tier-0 size fit and N frames of both sizes do
    not; it completes.
  - `JitSwap/RedirectAndSwapWhileRunning`: 03's `RedirectWhileRunning` with sites and entries,
    `ECO_JIT_TIER_ROUNDS` rounds.
  - `JitSwap/RefusedLoopStaysTier0`: a loop refused by rule 2 finishes with the exact result and
    0 transfers.
  - Script cases: `crash-in-loop-entry` (a crash after a transfer prints `__eco_loop.<k>.<f>` as
    frame 0 and no `__eco_body.<f>` frame), `perf-map-swap` (the perf map has a line per entry).
  - **Legs**, outputs compared with the tiering-off legs: (1) *swap-only*: the JIT E2E suites
    (filtered as 06's forced legs) and `run-eco-run-tests-tier` with `SYNC=1`, forced mode and
    `SWAP=only`, once plain and once under the walk check with the tiny nursery; (2) *swap-on,
    forced*: the same suites with `ECO_RUN_TIER_HOT_MS=0`, `DRAIN=1` and `SWAP=on` (transfers
    happen at whatever iteration the publication lands on); (3) *check*: `SWAP=check` with the
    sampler. Each of (1) and (2) once more under `count-loops`. The legs report how many programs
    transferred; only outputs and exit statuses are asserted, except for the fixtures above.
  - Best effort (stores race exit): `run_cache_test.py` case `swap-keys-apart`. The proof is
    `LoopSwapRequestKey` and `FactsRoundTrip`.
- **L8. Measurement.** `OneLongCall`; the rows of Design 10; the decision record. Untiered check
  per R-B9 with the rebuilt stock `eco-run`.
- **L9. The masked check (only if the flag "the check costs" is yes).** Under a counting form,
  the site first tests the low `kTierSwapMaskBits` bits of the unit's count and loads the word
  only when they are zero; the site then does the latch's increment itself and `addUnitCounters`
  skips that latch. *Tests:* `MaskedSite`; the `check` rows again.
- **L10. Record and contract.** The decision record and "As built" in this file; the invariants
  (below); the index's Part 2 row, 3.1, 3.5, 3.7 and 3.8.

---

## Acceptance

1. All tests above pass; `jit-tier-tsan` and `jit-scheduler-tsan` clean; `check-run-cache-env`
   green.
2. With the switch at `off`: tier-0, tier-1 and AOT objects sha256-equal to the phase's start;
   every existing leg unchanged; unit logs unchanged.
3. In the swap legs outputs are identical to the tiering-off legs; in the `only` fixtures every
   call transferred.
4. The census table is recorded, with the share of loops admitted on Bench and on the compiler.
5. The decision record is complete in the form of Design 10, with at least 3 passes behind every
   primary figure, every run listed with its load, and the word derived by the rule.
6. Nothing in `docs/`, `--help` or a shipped host names the switch. No default changed.
7. This file's front matter and "As built" are updated; the index's Part 2 row says "built".

A performance figure fails no criterion (U3).

---

## Requires of 07/08

07 and 08 are built before this phase. The index's rule holds: **whatever they land without, L1
does as a refactor**, with their behaviour and tests unchanged. The items are structural.

Requires of 07:

1. The list of symbols a tier-1 object must define is taken from one place, the lowered unit's
   `bodies`, by the pre-link check, by `hotObjectRefusal`'s caller and by the store. No second
   site recomputes it as `bodyPrefix + owned[k]`.
2. `UnitRequest`'s field-count guard stays the one place where a new request field is classified
   (it reads 5 after phase 6.5; 07's plan still says 3).
3. `encodeUnitFacts` and `decodeUnitFacts` stay the only reader and writer of the facts text.
4. The tier job's per-unit state (`tierLowered_[u]`) carries the whole `LoweredUnit`, so a new
   output field travels from `lowerHot` to `publishHotUnit` on a hit and on a miss.
5. `JitTierCache/coldStoresAfterPublish`'s assertion "every stored body starts with
   `__eco_hot.`" is made about requests without loop entries (true of every request 07 makes).

Requires of 08:

6. No code and no test whitelists the two body prefixes: the listeners keep taking every named
   code symbol, and `perf-map-tier` and `tierBodiesInCodeMap` assert what they expect about
   `__eco_hot.` and `__eco_body.` names without asserting that no other name exists.
7. Nothing else. 08's fixtures that expect a spinning loop to stay in `__eco_body.` after a
   redirect (`crash_tier.mlir` mode 1, `crash-in-cold-after-redirect`,
   `JitTooling/tierCrashInColdAfterRedirect`) run with the switch at `off` and stay true. 08's
   docs sentences ("a call that started before the switch keeps running in `__eco_body.f` until it
   returns") and SYS_011's two frame forms stay true of the shipped product; this phase adds the
   third form in its own invariant rows only.

---

## Gives to 09/10

- **09 (tuning):** tunes nothing of this phase and reads none of its rows for its own choices.
  After its freeze it takes **swap rows** beside 6.5's detector rows: EV1-EV3, TD1-H, json-long,
  W6a and W7 under `sample+swap` and `count-loops+swap`, interleaved with its tiered rows, on the
  test host built from the frozen tree, into its decision record. Its stack check (D18) is
  unaffected: a transfer never deepens the stack. Its D17 gauge of hot code left at `-O0` gains
  one line, the sampled tier-0 time of armed units with and without swapping. If the swap code was
  already removed, 09 says so instead.
- **10 (switch-on):** ships without loop swapping. Its final decision record gains a section
  "Loop swapping" beside "Detector": this phase's record, 09's swap rows, the census, and the
  keep-or-remove state of the code. Its docs sentence "no OSR (a long loop inside one call stays
  in tier 0 until it returns)" stays true of what ships. If the user rules that swapping ships, a
  new plan precedes step 10; it would have to settle at least: the product spelling and whether it
  is on by default under `--optimize`; a parity leg in the `only` mode with `--require-hot` reading
  transfers; SYS_011 and the docs' third frame form; whether tier-0 objects may differ from
  untiered ones under the sampler; and 08's three fixtures.

---

## Invariants and documentation

**New rows** (six fields, no `;` inside a field), written by L10, after CGEN_108 and HEAP_106:

- **CGEN_109 `JitLoopSwap`** (experiment only): the request form `loopSwap` (keyed, a line only
  when set, `None` in every shipped host); `planLoopSwaps` runs on the translated IR, which is the
  same for both tiers, and admits a loop by the six rules; a swap site is a volatile load of the
  unit's word and a never-taken branch on each admitted back edge, and its cold block stores the
  live-ins and makes a `musttail` call of the function's own translated type with the call-site
  attribute `gc-leaf-function`; a loop entry is a clone of the function with its type and stamps
  that loads the live-ins and continues at the header; a tier-1 object with entries defines only
  bodies and entries; tier-1 code has no counter and no swap check; a loop that cannot be given a
  guaranteed tail call has no site; AOT output is unchanged byte for byte.
- **HEAP_107 `JitLoopSwapTransfer`** (experiment only): the swap page (the transfer area and the
  per-unit words, in the slab, never a root, never re-protected); no call and so no collection
  between the first store into the area and the last load out of it; the swap call is not a
  statepoint because the tier-0 frame does not exist while the callee runs, the one use of the
  attribute that does not mean the callee cannot collect; the transfer relies on one mutator per
  process (HEAP_007); the engine arms a unit only when the tier-0 and tier-1 swap facts are equal,
  by one release store after the slot stores of `publishHot`; the word never changes again and the
  table lives until the engine is destroyed.

**Amended rows** (each keeps its field count):

- CGEN_106: "and its request's body prefix and counting form" gains "and loop-swap form
  (JitLoopSwap)".
- CGEN_107: "refuses a tier-1 object that defines a global symbol other than its bodies" gains
  "and, when the request asks for them, its loop entries (JitLoopSwap)".
- CGEN_108: "A tier-1 object never counts" gains "and carries no swap check".
- HEAP_105: the publication order gains the swap table (with the body addresses) and the swap
  word's store (after the slot stores); the refusal list gains the area's name.

**Not touched:** HEAP_101, HEAP_102, HEAP_106, JITC_001 ("every field of UnitRequest guarded by a
field count" covers the field; the facts section is named in CGEN_109), SYS_011, SYS_014,
`docs/`, `--help`, `THEORY.md`, `design_docs/theory/` (the feature is not a product feature; this
plan and the two rows are its record).

### Removal (if swapping is not kept)

One change, after the final decision: `EcoLoopSwap.{h,cpp}`; `EcoLoopSwapPage.{h,cpp}`;
`LoopSwap`, the three name constants, `UnitRequest::loopSwap`, `LazyUnitNames::loopSwap`, the key
line and the field counts back to 5 and 5; `LoweredUnit::swap` and the facts section; the calls
in `lowerUnitModule` and its refusals and post-backend check; the entries in `bodies` and the
`checkRelower` rule; the engine's page, symbols, external-name rules, kept facts, comparison,
table and word store; `TierSwap`, the two limits, the option fields and the totals; the test
variable and the script selector; the three tool options; `JitSwapTest.cpp`, the TSan arm, the
script cases, the cache case; the unit-log additions; CGEN_109 and HEAP_107 set to `retired` and
the four amendments reverted. Kept: this plan and `benchmarks/eco-run-tiering-swap/` as the
record. The check of the removal: tier-0, tier-1 and AOT hashes equal to before it, every leg
green.

---

## Gates

Once each, output to files, read from there.

- The new tests; `build/test/test --filter Jit`; `--filter Unit`; `run-eco-unit-digest-test`;
  `jit-tier-tsan`; `jit-scheduler-tsan`; `check-run-cache-env`; `run-eco-run-tests`;
  `run-eco-run-cache-test`; `run-eco-run-tests-tier` and `-tier-drain` (switch off).
- The swap legs of L7.
- Hashes with the switch off equal to the phase's start; the sited and entry sets recorded.
- R-B6's known defects and the three tiny-nursery failures of 6.5's report do not fail a leg.

**Held until the user says** (listed as "remaining, on the user's go"): the whole test binary
and `stress-test`, `--target full`, `--target check`, `--target bootstrap`, the static musl
Docker check, and the Mac and Windows builds and gates.

---

## Risks

| risk | shows as | what to do |
|---|---|---|
| the admission rules refuse most real loops (allocas for closure-call arguments, tagged words) | L2's census | the widening rule of Design 2, before L3; the share admitted is in the record |
| `eco-gc` or eco's backend treats the `musttail` call differently from the scratch check | `SiteIsTailCall`, L4's disassembly | a correctness blocker for L4; no site is shipped to L5 without the jump shown |
| a collector can need mutator roots between statepoints | L0's reading | the transfer area becomes a registered root range, designed before L5 |
| the two tiers' translated IR differ for some function (a future change breaks CGEN_107's "same owned definitions") | unequal digests, `tierSwapRefused` > 0 | the unit is not armed (sound); the count is in the record; a test fails if a fixture is refused |
| a live-in is stale or wrongly typed in the entry | `StateCarried`, `CollectAfterTransfer`, the `only` legs under the walk check | a correctness blocker; fix with a failing test first |
| the check costs more than expected on small loops | the `check` rows | recorded (U3); L9 |
| entries double tier lowering time or tier-1 code | the flag "entries cost" | recorded; option C3 (one multi-entry clone) is the named follow-up |
| irreducible outer loops in inner-loop entries optimise badly | W4's per-workload table | recorded; restrict entries to outermost loops as a measured variant |
| a transfer exposes a latent tiering bug (tier-1 code now runs from mid-loop states) | a wrong output in a swap leg | a correctness blocker |
| W4's and W5's noise bands are wide (11 % and 27 % in 6.5) | few readings outside `n` | the separators and the per-workload table carry the evidence; stated in the record |
| 07 or 08 land without a "Requires" item | L0's table | L1 does the refactor |
| the experiment's code stays in the tree unowned | drift | the removal list; step 10's record says keep or remove |

---

## Contract changes

For the index, applied with this plan on 2026-12-19: the Part 2 row and merge order; user ruling
U5; CGEN_109 and HEAP_107 reserved in 3.7; the note on the Goal's and the Non-goals' "no OSR"; the
risk row; the hand-off row; 09 depends on this phase. The names of "Provides" are this plan's
until the phase lands; the index's Part 3 takes them then (3.1 names and constants, 3.5 unit-log
pairs, 3.8 the test variable), in the same change as "As built".

---

## Open decisions

None blocks the phase. Decided here, open to the coordinator:

1. The switch is `ECO_RUN_TIER_TEST_SWAP` (test hosts only). A bare `ECO_RUN_TIER_SWAP` or a
   `--tier-swap` option is left free for a product spelling.
2. No plain-call fallback: a loop without a guaranteed tail call is not swapped (Design 1, C2).
3. Base level 0 only (Design 9).
4. One clone per loop, at most `kTierSwapMaxLoops` per function (Design 1, C3).

For the user, after the record exists:

5. Whether loop swapping is kept, and if kept whether it ships in step 10, under which detector
   settings, and on by default or not ("Gives to 09/10" lists what a ruling to ship sets in
   motion).
6. Whether tier-0 code may differ from untiered code under the sampler when swapping is on. It
   must, if swapping ships with sampling; that gives up a property the sampler has today.
7. Whether units above `kTierMaxUnitOps` should be reconsidered because of loops
   (`dc-list-mapn`): out of this phase's scope, a question for 09.

---

## UNVERIFIED

- Everything about 07's and 08's code (not built).
- That no collector action needs the mutator's roots between statepoints (L0).
- That eco's backend with `eco-gc`, selective frame pointers and the JIT object flavour emits the
  jump the scratch check showed (L4).
- Which backend marker expansions make cycles (they get no sites either way).
- How many loops each admission rule refuses (L2).
- That an optional seventh facts section needs no format-version change (L5; the fallback is
  named).
- The instruction form of the check in a real unit (the scratch file gave three instructions and
  one avoidable spill).
- That `StructuralHash` or the plan's own text is insensitive to the solo stamp
  (`PlanIgnoresAttributes` decides which is used).
- That `detect-run.py` can take the new rows without a rewrite.
- Whether `array-map-captured`'s remaining gap after tier-up is time in a tier-0 loop at all.

---

## Decision record

Measured 2026-12-19 (`benchmarks/eco-run-tiering-swap/results.md`, `runs.csv`), trimmed by user
ruling U7 to one run per arm under count-loops (two for W1), so the Design 10 verdict words are
read from single runs and no spread exists.

| workload | swap off | check | on |
|---|---|---|---|
| W7 OneLongCall, s | 8.53 | 8.59 | 5.15 |
| W6a LongCalls, s | 5.54 | 5.56 | 5.13 |
| W1 optimized self-compile, s (CPU s) | 105.66, 105.50 (266) | 106.67, 106.87 (268) | 108.74, 110.54 (295, 299) |
| W4 Bench jit-core, whole-list geomean ms | 91.87 | 91.83 | 94.23 |
| W3 Hello build, s | 31.27 | not run | 31.84 |

- **Under count-loops swapping is worse** on W1 (+2.9 % and +4.8 % wall, +11 to 12 % CPU), W4
  (+2.6 %) and W3 (+1.8 %, one run), and better on none of them.
- **"long loops leave tier 0": yes.** W7 -40 % (below untiered `-O2`, 5.28 s) and W6a -7 %, one
  transfer each.
- **"the check costs": about 1 % on W1** (+1.0 %, +1.3 %), 0.0 % on W4's whole list. Below the
  2 % set for L9, which was not built.
- **"entries cost": yes.** Tier-1 text x 1.85 and tier lowering time x 1.67 on W1. This, not the
  check, is what makes the `on` arm slower: every tier-1 object is lowered with a clone of the
  function per admitted loop, and the self-compile takes only 108 to 123 transfers.

The decision (keep, drop, or keep with lazy entries) is the user's; see "Open decisions" 5 to 7.
The obvious next variant, not built: lower a unit's entries only when one of its swap sites is
first reached, so the tier-1 lowering of a unit that never transfers costs what it does today.

## As built

Differences from the design above, each deliberate:

- **Names and limits.** `kSwapMaxLoops` = 4 and `kSwapAreaWords` = 32 (`EcoObjectLowering.h`).
  The planner is `EcoLoopSwap.{h,cpp}`, the page `runtime/src/jit/EcoLoopSwapPage.{h,cpp}`.
- **Admission.** As Design 2, with rule 2 already widened (an alloca whose uses are all in one
  block is admitted and the entry gets a fresh one) and a function-wide rule added: a function
  with an `eco_gc_push_stack_range` not closed in its own block has no site (it refused nothing
  in the three censuses). GC-pointer live-ins must be base pointers; the list markers that yield
  an object's own address count as bases. Rule 4's base+offset widening was not applied: the
  census admitted 68.6 % of Bench's loops, 70.0 % of the compiler's (84 % by count-loops weight).
- **`LoweredUnit::bodies` holds member bodies only**; entry names are in `LoweredUnit::swap`
  (`LoopSwapFacts`: digest and entries). `LazyUnitNames` has no loop-swap field.
- **An entry keeps its function's linkage** and is added to the unit's exports (capacity hoisting
  needs covered functions to keep their linkage).
- **The facts section `swap`** is an optional seventh section written only when not empty; the
  facts header version is unchanged.
- **`only` mode** does not count first calls into tier-0 code and its per-program check is "a
  unit tiered and no unit with sites was left unarmed"; `ECO_RUN_TIER_TEST_SWAP_LOG=<file>`
  appends one line of totals per program.
- **Under `check` the `refused` total counts every tiered unit with sites** (they have no
  entries by construction); it means something only under `on` and `only`.
- **L9 not built.** Detector rows other than count-loops, W2, W5, W6b and the 4-CPU rows not run.
- The collector question (L0): no collector needs mutator roots between statepoints
  (`ThreadLocalHeap.cpp` `collectStackRootsFromStackMap`, called only from `minorGC`, `majorGC`
  and `startMarkCycle` on the owner thread; `design_docs/parallel-gc.md` 3.2 and 5.1). HEAP_107
  records it.
- L4: on `List.foldl`'s body in Bench the check is `mov`, `cmp`, `jne` (no store) and the cold
  block ends `add rsp; jmp *rax`. Tier-0 text +5.6 % on all of Bench with sites, tier-1 +83 %
  with entries.
