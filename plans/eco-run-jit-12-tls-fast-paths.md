---
status: partial
updated: 2026-12-17
remaining: "step 6 compiler-sized run (bootstrap), step 7 static musl Docker check (user), step 6 run-jit-run-e2e (user's go)"
---

# `eco run` JIT 12: TLS fast paths in JIT code

Part of the series indexed in `plans/eco-run-jit.md`. The lazy-engine contract of 2026-12-15
(`CONTRACT-LAZY`, master rulings M32 and M33) overrides the index where they disagree. Master
rulings applied: M1 (row `CGEN_104` `JitHostTls`), M8 (the acceptance list), M13 (the one GO
rule), M15 (no hook between `initThread` and `__eco_init_globals`), M21 and M28 (this plan exists
only if 11 is GO), M22 (12 extends 05's and 11's types), M23 (`ECO_JIT_TLS`), M25 and M31 U2
(Windows), M29 and M34 (order 01, 02, 03, 04, 05, 06, 07, 08, 09, 10, 11, **12**, 13, 14, 15: a
change to code an earlier plan created is a step of this plan), M33j (AOT objects unchanged),
M35a (01 owns R-12), M35d (`ECO_JIT_UNIT_MAX_OPS=0` is the one-function-per-unit value), M35j (no
stub cache kind), M35k (05 owns the object and listener interface; 11 implements it on JITLink).
The review (`reviews/10.md`, findings R10-1 to R10-11) is answered in the text where each finding
applies.

**Changes in the lazy rewrite (2026-12-15).** "05" now means the lazy engine
(`plans/eco-run-jit-05-lazy-engine.md`, contract section 3): the whole-program
`lowerMlirToObjects` is gone; the program is lowered one **unit** at a time on the engine's
compile threads, the first time one of the unit's functions is called, after an up-front **stub
block** and **data unit** (contract 3.1, 3.4, M33i). So the GOTTPOFF-to-GOTPCREL rewrite runs per
object as each unit links, inside `EcoJIT::linkObject`, on a compile thread. The claim that
inline-TLS JIT objects are byte-identical to `eco make` objects is withdrawn: unit objects are
renamed and declare stubs (contract 3.4, M33j), so step 4's identity check became a structural
check of the objects. Step 0 and rule R-12 are unchanged.

**Reconciliation (2026-12-15, after 05's revision and 06).** Every name of 05 is now 05's final
one: the unit lowering options are `eco::ObjectLoweringOptions` (`EcoObjectLowering.h`), carried
into each unit by `eco::UnitRequest::lowering` and turned into a job by `eco::lowerUnitModule`;
the engine set-up is `eco::jit::loadProgram` (`EcoProgramLoader.cpp`, 05 Design 2 steps 4-5); the
object path is `EcoJIT::linkObject(buffer, anchors)`, whose first statement applies 11's
`EcoJITOptions::objectTransform`; the dump tool is `eco-native-lower-check --out=<dir>`
(`EcoNativeLowerCheck.cpp`). 05 writes the stub block as **bytes** into the code slab (no MC, no
object, no relocation, no linker) and only announces it to listeners (`announceObject`, as
`<eco stub object>`), so the rewrite never sees it and the earlier "the stub object passes
through the rewrite" is withdrawn. 05 has no TLS refusal and no `linkerBindsTls()`; this plan
no longer replaces one (Design, "`EcoJIT` changes").

**Chain of conditions.** Each one must hold before the next is looked at:

1. **11 is GO** (M21, M28). If 11 stops at its step 0, the series ships on RuntimeDyld. Then this
   plan is NO-GO without measuring anything: RuntimeDyld links `GOTTPOFF` silently wrong (05
   spike 2), so inline TLS needs JITLink.
2. **R-12 is GO** (M13, measured by 01's sessions in step 0).
3. Only then do steps 1-9 run.

## Goal

AOT code reaches two per-thread runtime words without a call:

- `eco_tl_bump_state`, the address of the nursery bump state (HEAP_034);
- `eco_tl_root_sp`, the shadow root stack cursor.

It reads both through initial-exec TLS. JIT unit objects (05's `Jit` flavour, `inlineTls =
false`) call instead: `eco_bump_state()` per allocation and three `eco_gc_*stack_range*` functions
per rooted call site.

When this plan is done (both conditions GO), on Linux x86-64 glibc under JITLink:

- `eco-run`, `EcoRunner` and `ecoc -emit=jit` (the hosts of 05's lazy engine) lower every unit
  with inline TLS: the unit's code uses the same TLS access forms as an AOT partition. The unit
  objects are not byte-identical to `eco make` objects and never were meant to be under the lazy
  engine: they are renamed (`__eco_body.n`), declare the stubs and the data they use, and are cut
  by the unit plan, not by EcoSplit's partitions (contract 3.3, 3.4, M33j).
- The initial-exec relocations (`R_X86_64_GOTTPOFF`) of each object are rewritten into plain GOT
  loads (`R_X86_64_GOTPCREL`) on 11's object-transform path, the first statement of
  `EcoJIT::linkObject`, before 05's capacity check and link: per unit on the compile thread that
  links it, and once up front for the data unit (which has nothing to rewrite). The stub block
  is bytes 05 writes and never passes through `linkObject`. The two names are defined as
  absolute symbols whose values are the host's thread-pointer offsets.
- The *executed* access still differs from AOT. In a linked executable, the static linker relaxes
  initial-exec to local-exec: an immediate offset (`movq $-0x100,%rax`). The JIT keeps the GOT
  load (`movq GOT(%rip),%rax`), which LLVM hoists into a register once per function.

Everything else stays on the call form: RuntimeDyld (any platform), static musl and macOS arm64
until verified, Windows (RuntimeDyld there, M25; `eco run` itself is enabled, M31 U2), and runs
with `ECO_JIT_TLS=0`.

**What step 0 can promise.** R-12 compares two AOT builds of the benchmarks: `aot` (local-exec
immediates) and `aot-notls` (calls). That is the master's proxy for the JIT's gain (M13). It is
not an exact measure, and its error has no known sign, because two effects pull opposite ways:

- **Towards over-estimating:** with this plan, JIT code does a GOT load where `aot` has an
  immediate.
- **Towards under-estimating:** JIT calls to `eco_bump_state` go through a stub or GOT entry in
  the slab (M19), while `aot-notls` calls directly. 01 notes this one (01, D-5).

**Expected outcome, without prejudging it.** Both fast paths were measured flat on the AOT
self-compile wall when they shipped:

- the bump state at −0.03 % (`plans/inline-bump-state-tls.md` §4.2);
- the root-stack cursor "flat, no counter improved" (`plans/gc-root-registration-cost.md` §10.3).

So the self-build arm is unlikely to fire. The suite arm (allocation-heavy microbenchmarks) has
never been measured. That is what step 0 is for.

Non-goals:

- TLS defined *in* JIT code (needs the ORC runtime, which this LLVM does not ship).
- Any change under `runtime/src/allocator/`, so `test/tla/README.md`'s models are not involved.
- Any change to the stub block, the data unit, the resolver or the unit plan (05's): none of them
  holds a TLS reference in JIT code (Design, "Which objects carry TLS references").
- Linux aarch64 (not an eco target: `kEcoTargetCPU` is `apple-m1` on AArch64,
  `runtime/src/codegen/EcoBackend.h:74-78`).
- A macOS form (see Design, "Platforms").
- User documentation (15 lists `ECO_JIT_TLS` in `docs/eco-run.md` if this plan is GO).

## Depends on / provides

### Uses (earlier plans' fixed text)

| from | interface | use |
|---|---|---|
| 01 | item 8.2 `peak.sh --set=all --engines=aot,aot-notls tls-probe`; with a bootstrap item 8.4: `local-dev/bench-history/bin/selfbuild.sh --no-build tls-base`, `tls-selfbuild.sh tls-off`; `compare.py rules --peak-tls --selfbuild-base --selfbuild-tls`; rule R-12; `peak.sh`'s check that `aot-notls` has ≥ 1,000 calls to `eco_bump_state`; `compare.py peak <id> <engine> <base> --base-run <id>` (01, D-5, D-6, D-7 rule R-12, steps 6 and 8 items 8.2 and 8.4, Appendix B.7 `peak.sh`, B.8 `compare.py`) | step 0, step 6 |
| 02 | no hook between `initThread` and `__eco_init_globals` (M15) | there is no mutator-thread check (R10-2) |
| 07 | `runtime/src/jit/EcoRunDriver.cpp`: `eco::run::prepareProgram`, which fills `eco::jit::LoadOptions` (its `engine` field is the `EcoJITOptions`) and calls 05's `loadProgram`, and its `--verbose` lines; `docker/static-build.Dockerfile` block of 07 step 7 (`/tmp/eco-smoke/jitsmoke`, `main.mlir`, `aot.out`) | steps 5, 7 |
| 03 | thread-local symbols are never in the generated table; the pre-check skips thread-local declarations; "resolving them is 12's" (03, "Depends on / provides", "Selection rule", "The pre-check (M18 (a))", T1); the pre-check reads every external declaration of the up-front module (contract section 4, row 03); `registerSymbols` body (03 step 4 item 4) | step 3 adds the two definitions |
| 05 (lazy engine) | contract 3.1 (the up-front set-up: module, unit plan, stub block, data unit, init and main units), 3.4 (symbols `n`, `__eco_body.n`, `__eco_slot.n`), 3.5 (compile threads), 3.6 (unit lowering through EcoSplit's partition building and `runEcoBackend`'s partition worker, flavour CGEN_103). From 05's plan: `eco::ObjectFlavour { Linker, Jit }` and **the unit lowering options** `eco::ObjectLoweringOptions { optLevel, flavour, unitMaxOps, verbose }` (`runtime/src/codegen/EcoObjectLowering.h`, 05 step 2 item 4); `eco::UnitRequest { moduleName, owned, lowering }` and `eco::lowerUnitModule(module, request)` (`runtime/src/codegen/EcoUnitLowering.{h,cpp}`), whose job table sets `EcoBackendJob::inlineTls = false` (05 Design 5 step 3: "CGEN_103 (12 may set it)"); **the engine set-up** `eco::jit::loadProgram` (`runtime/src/jit/EcoProgramLoader.cpp`, 05 Design 2 steps 4-5: it builds the `ObjectLoweringOptions` it gives `LazyEngine::create` and calls `EcoJIT::create(LoadOptions::engine)` before the stub block and the data unit); `EcoJIT::create(const EcoJITOptions &)`, `EcoJIT::linkObject(buffer, anchors) -> Expected<JitObject>` (05 Design 9: capacity check, one `ResourceTracker`, one lookup, stack map section, listeners; links serialised under `linkMutex_`), `EcoJIT::announceObject`, `EcoJIT::lookupAll`, `EcoJIT::registerSymbols` (03's body), 03's up-front check and per-unit `checkUnitSymbols` (which skip thread-local declarations, 03); `eco::jit::StubBlock` (bytes, 05 Design 7); the CMake library `EcoProgramLoader` (holds `runtime/src/jit/*.cpp`, 05 step 3); **the dump tool** `eco-native-lower-check <in.mlir> -O<l> --out=<dir> [--unit-max-ops=<n>] [--units=<k,...>]` (`runtime/src/codegen/EcoNativeLowerCheck.cpp`, 05 step 6: `plan.txt`, `unit-<k>.o`, `data.o`, `stubs.bin`, `stubs.txt`); row CGEN_103 | steps 1, 3, 4 |
| 11 | `JITLinkerKind`, `EcoJITOptions::{linker, objectTransform}` (`eco::jit::ObjectTransform`), member `objectTransform_`, `EcoJIT::linker()`, member `linker_`, `selectJITLinker`, `ECO_JIT_LINKER`; `linkObject` applies `objectTransform_` first, then 05's capacity check and link, on both linkers (11, Design 2 `linkObject`, Design 6 `objectTransform`, step 0.6); `EcoJITLink.cpp` in 05's engine library; `eco-run: JIT linker: ...` under `--verbose`; step 2's gate commands, step 3's compiler-sized run, step 4's Docker block (`/tmp/eco-smoke/elmbytes`); step 7 may make `rtdyld` an error on POSIX (11, steps 2-7) | steps 2-7 |
| 08 | bound A2 on the `Stack walk (HEAP_101):` block (08, Design 5 "Statistics (bound A2)", "Acceptance criteria" A2); `ECO_GC_WALK_CHECK=1` and its `[gc] FATAL: stack walk check` line (08, Design 4 "Differential mode") | step 6 |
| 10 | `run-jit-run-e2e`, `test/support/heap-tiny-nursery.json`; the `--eager` control and the one-function-per-unit leg (M35n) | step 6 |
| 05 (environment) | `ECO_JIT_EAGER=1` (every unit before `main`), `ECO_JIT_UNIT_MAX_OPS=0` (one function per unit, M35d: nearly every call goes through a stub) | step 6 |

### Provides (all new)

| name | kind | where | for |
|---|---|---|---|
| `eco::kTlsBumpStateName`, `eco::kTlsRootSpName`, `eco::kInlineTlsSymbols` | constants | `runtime/src/codegen/EcoTlsSymbols.h` | backend, rewriter |
| `eco::jit::HostTlsOffsets { int64_t bumpState; int64_t rootSp; }` | struct | `runtime/src/jit/EcoJitTls.h` | `EcoJIT`, engine set-up |
| `hostTlsOffsets()`, `checkHostTlsOffsets(const HostTlsOffsets &)`, `rewriteInlineTlsRelocations(std::unique_ptr<llvm::MemoryBuffer>)`, `decideHostTls(const eco::EcoJITOptions &, std::string *offReason)`, `decideHostTlsWith(const eco::EcoJITOptions &, const char *ecoJitTls, std::string *offReason)` | functions, `namespace eco::jit` | `runtime/src/jit/EcoJitTls.{h,cpp}` | `EcoJIT`, engine set-up, `eco-run`, tests, 13 |
| `EcoJITOptions::hostTls` (`std::optional<eco::jit::HostTlsOffsets>`) | field | `runtime/src/jit/EcoJIT.h` | engine set-up, tests |
| `eco::ObjectLoweringOptions::jitInlineTls` (`bool`, default false); each unit reads it as `UnitRequest::lowering.jitInlineTls` (no field of its own) | field | `runtime/src/codegen/EcoObjectLowering.h` (05); honoured in `eco::lowerUnitModule` (`EcoUnitLowering.cpp`, 05) | engine set-up, 13's key |
| `eco-native-lower-check --jit-inline-tls` | tool flag (05 step 6 names it) | `runtime/src/codegen/EcoNativeLowerCheck.cpp` (05's dump tool) | step 4's structural check |
| `ECO_JIT_TLS` | environment (M23: keyed by 13) | read by `decideHostTls` on every call | exactly `0` forces the call form |
| `ECO_JIT_TLS_MUSL` | CMake option, default OFF | top-level `CMakeLists.txt` | lets a static musl build try inline TLS (step 7) |
| row `CGEN_104` `JitHostTls` | invariant | `design_docs/invariants.csv` | |

**For 13 (lands after this plan).** The value 13 keys is the one this plan reports:
`eco::jit::decideHostTls(<engine options>, nullptr).has_value()`. It is deterministic within a
process, and the engine set-up (`loadProgram`) passes exactly that value to
`ObjectLoweringOptions::jitInlineTls` and, as offsets, to `EcoJITOptions::hostTls`. It is one
value for the whole run. 13 keys each code-unit and data-unit entry from `UnitRequest`,
field-counted (05 Design 5), so the new field reaches the key through `UnitRequest::lowering`
without a separate rule; the field count of 13's key over `ObjectLoweringOptions` grows by one.
The data unit does not change with it (it carries no TLS reference), but keying it too costs
nothing and keeps 13's rule simple. There is no stub-object entry to key: the stub block is bytes
rebuilt each run (M35j). The engine set-up overwrites any `hostTls` a caller put in
`LoadOptions::engine`, so a caller's `hostTls.has_value()` is **not** that value before
`loadProgram` runs.

**For 13, 14, 15 and 06.** Objects enter an engine only through `EcoJIT::linkObject` (05 Design
9; 11 implements the same call on JITLink), never through 11's `lljit().addObjectFile` directly;
otherwise the rewrite is skipped and JITLink fails on `GOTTPOFF`. That holds for every unit, the
data unit, an object 13's cache returns, and any object a later series re-lowers on the same
slots (14 designs that re-lowering; contract M32 U8 answer 3). 06 lowers units ahead of demand
but links them only on the first call (M34), so the rewrite runs at that link, not during
speculative lowering. A caller may still set `EcoJITOptions::objectTransform`: the rewrite runs
after it.
15's `docs/eco-run.md` lists `ECO_JIT_TLS` if this plan is GO. 15's Docker changes keep this
plan's step-7 block last in the `eco-builder` stage, or copy `eco-run` out before it (the block
rebuilds `eco-run` twice).

## Current state (verified 2026-12-15; line numbers are of today's tree, before 02-05, 07 and 09-11)

### What the backend emits

- `runEcoBackend` passes `allowTls = (job.kind == BackendKind::EmitObjectFile)` to:
  - `applyCapacityHoisting` (`runtime/src/codegen/EcoBackend.cpp:5356-5359`);
  - `expandInlineAllocs` (`:5373-5374`);
  - `expandInlineAllocsDyn` (`:5375`);
  - `expandRootRangeOps` (`:5385-5386`).

  05 replaces these tests with `job.inlineTls && job.kind == BackendKind::EmitObjectFile` (05
  step 2 item 1; `inlineTls` defaults to true, so AOT is unchanged), and `lowerUnitModule` sets
  `inlineTls = false` for every unit (05 Design 5 step 3, CGEN_103).
- `bumpStateInlineEnabled()` is true unless `ECO_INLINE_BUMP_STATE` is exactly `0` (`:1441-1447`).
  `rootStackInlineEnabled()` is true unless `ECO_TLS_ROOT_STACK` is exactly `0` (`:1757-1763`).
- `getOrCreateBumpStateTls` (`:1451-1461`) and `getOrCreateRootSpTls` (`:1767-1777`) declare
  `@eco_tl_bump_state` and `@eco_tl_root_sp`: `ptr`, `ExternalLinkage`, no initialiser,
  `InitialExecTLSModel`, align 8. These are the backend's only TLS references; the other four
  root-stack words are never referenced by compiled code. Every use of the two globals is an
  instruction inside a function body: the bump state in `expandInlineAllocs` (`:1553-1556`), in
  `expandInlineAllocsDyn` (`:1679-1680`) and in capacity hoisting (`:4800-4803`); the root
  cursor in `expandRootRangeOps` (`:1809`, `:1830`, `:1842`, `:1857`). No other file under
  `runtime/src/codegen/` creates a thread-local global or a TLS model (`grep -rn
  "TLSModel\|CreateThreadLocalAddress\|thread_local_" runtime/src/codegen/` finds only these lines
  and `LoweringStats.cpp`'s C++ `thread_local`). So an object without function bodies has no TLS
  relocation.
- `emitBumpStateAddr` (`:1465-1471`) emits `llvm.threadlocal.address` plus a load, or, without
  the TLS global, `call ptr @eco_bump_state()`.
- `eco_bump_state` is `memory(none)`, `speculatable` and gc-leaf (`:1544-1552`). Its body reads
  `tl_heap_` (`runtime/src/allocator/RuntimeExports.cpp:292-296`).
- `expandRootRangeOps` (`:1794-1872`) inlines `point`, `restore` and every `push` whose count is a
  constant in [1, 64] and whose base is provably non-null. The other pushes keep the call.
- The non-inline root calls go through `Allocator::instance().getRootSet()`
  (`RuntimeExports.cpp:4815-4828`).
- Comments that say the JIT cannot use these forms: `EcoBackend.cpp:1424-1436`, `:1516-1519`,
  `:1736-1738`, `:1790-1793`, `:5371-5372`, `:5381-5384` (05 may rewrite some of them).

### Runtime side

- Definitions:
  - `extern "C" constinit thread_local void* eco_tl_bump_state
    __attribute__((tls_model("initial-exec"))) = nullptr;` (`Allocator.cpp:150-151`; declared
    `RuntimeExports.h:360` inside its `extern "C"` block (`:65`), without the model attribute);
  - the six root-stack words (`RootSet.cpp:20-32`; declared `RootSet.hpp:82-101`, `extern "C"`
    inside `namespace Elm`).
- `Allocator::setThreadHeap` is the only writer of the bump-state word and of the root bases
  (`Allocator.cpp:153-175`; contract `Allocator.hpp:546-552`).
- Archives are PIC (`CMakeLists.txt:35`). The attribute makes every access initial-exec. In an
  executable, PIE or static, each word is at a link-time constant offset from the thread pointer.
- `eco-run`, `test` and `ecoc` are executables (`build/test/test` is a PIE; `libEcoRunner.a` is
  static), so the runtime's words are in their static TLS blocks.

### Objects and linkers (spikes of the first draft and of the review, `reviews/r10/`)

- **Relocations.** Real AOT objects at -O0 and -O2, with and without capacity hoisting, carry
  exactly one TLS relocation form (review):
  - type `R_X86_64_GOTTPOFF`, addend −4, against `eco_tl_bump_state` (3,516-3,765 per object of
    HashTypedTest) or `eco_tl_root_sp` (42-80);
  - always on `movq disp(%rip), %reg`. The destination can be r8-r15, for example
    `4c 8b 15` at `__eco_list_append_k0+0x1cb`.
- **JITLink** (this LLVM, commit `8d4fc8f1`) fails graph building with `Unsupported x86-64
  relocation type R_X86_64_GOTTPOFF`, before any plugin. That was reproduced on the -O2 object.
- **The rewrite works.** With `GOTTPOFF` rewritten to `GOTPCREL` in a copy, the real -O0 and -O2
  objects link (3,596 and 3,765 entries). With `-abs` negative values, `jitlink-check` confirms:
  - the GOT entries hold the full 64-bit values (`0xffff…c0`, `0xffff…80`);
  - the displacement points at the entry.

  JITLink turns an undefined symbol into an external whatever its `st_type`.
  `RequestGOTAndTransformToDelta32` is never relaxed (`JITLink/x86_64.h` GOTTableManager).
- **RuntimeDyld** loads the unrewritten object silently, but the GOT slot does not hold the
  resolver's value (first draft; 05 spike 2: "links GOTTPOFF silently wrong"). The rewritten
  object under RuntimeDyld could not be checked: `llvm-rtdyld` crashed on the check expression.
  So inline TLS is **JITLink only** (R10-4).
- **The offset.** Glibc, gcc and clang, PIE and `-static`:
  - `&var - %fs:0` is equal on the main thread, on plain threads and on a 64 MiB-stack thread,
    and `%fs:off` reads each thread's own word (`10/spike/tpoff.c`);
  - an `asm` load of `eco_tl_bump_state@GOTTPOFF(%rip)` gives the same value (`tpoff2.c`).
- **macOS arm64.** Darwin has no initial-exec model. AOT code reaches a thread-local through a TLV
  descriptor (`ARM64_RELOC_TLVP_LOAD_PAGE21/PAGEOFF12`) and calls its thunk. JITLink without a
  MachO platform treats TLVP requests as GOT requests
  (`/opt/llvm-mlir/include/llvm/ExecutionEngine/JITLink/aarch64.h:792`, `:808`, `:813`).
  **UNVERIFIED**: this LLVM has no AArch64 target.

### Threads that run compiled Elm code

Only the mutator:

- HEAP_007 (`invariants.csv:396`): one mutator per process;
- SYS_003 and SYS_004 (`:793-794`): service threads and the IoReactor never call Elm;
- HEAP_053 (`:753`): GC helpers read per-heap state, never the mutator's TLS.

The benchmark driver's `allowMultipleMutators` gives each thread its own words at the same
offsets.

## Design

### Option chosen: a rewrite on 11's object-transform path

| | JITLink plugin | **rewrite first in `linkObject`** | a third backend flavour (`ptr addrspace(257)` at an absolute offset symbol) | call form |
|---|---|---|---|---|
| feasible | no: the graph builder fails first | yes (spikes) | yes (`llc` spike: the same instructions, relocation `REX_GOTPCRELX`) | yes |
| unit code uses AOT's TLS access instructions | n/a | **yes** | yes | no |
| backend change | n/a | none | a new emission mode and its tests | none |

The eager draft also counted "JIT object = `eco make` object" for the rewrite. That no longer
holds for any option (unit objects are renamed, contract 3.4), so the choice rests on "no backend
change". A linker-neutral variant without any TLS relocation (Julia's) is an open question for
the master, not part of this design ("Open questions for the master").

`EcoJIT::linkObject` (05 Design 9) applies 11's member `objectTransform_` to every object as its
first statement, before 05's capacity check and the link, on both linkers (11, Design 2
`linkObject`, Design 6 `objectTransform`, step 0.6). This plan uses that path and does not edit
`linkObject`: `EcoJIT::create`, when `options.hostTls` is set, stores in `objectTransform_` a
function that runs the caller's `EcoJITOptions::objectTransform` (if any) and then
`rewriteInlineTlsRelocations`. So the rewrite cannot be skipped for any object `linkObject`
accepts on an engine with `hostTls`, and the option field stays usable by other callers.

### Which objects carry TLS references (lazy engine)

The lazy engine puts three kinds of code or data into the slab; only two of them are objects
that go through `linkObject` (05 Design 2, 6, 7, 9):

| what | when it enters | TLS relocations with inline TLS | what the rewrite does |
|---|---|---|---|
| a **unit** (a function plus the callees certain to run with it, contract 3.3), including a pinned unit (05 Design 8) and an object 13's cache returns | `linkObject` from `linkAndPublish`, on the first call of one of its functions, on a compile thread while the mutator waits (M33d); the start-up and pinned units before `main`; every unit before `main` with `--eager` | `GOTTPOFF` against the two names, wherever its functions allocate or push roots | rewrites them; refuses anything else (next section) |
| the **data unit** (every global definition, M33i) | `linkObject`, up front, after the stub block and before any unit | none: it holds no function body, and every TLS use the backend creates is an instruction in a function body ("Current state") | returns the same buffer, uncopied |
| the **stub block** (stubs `n`, lazy entries, the CIE/FDE, slots `__eco_slot.n`) | written up front by `StubBlock::create` straight into the slab, then reported to listeners with `announceObject` as `<eco stub object>` | none, and it cannot have any: it is bytes 05 writes with every displacement computed from final addresses; it has no relocation, no symbol table and no section a linker reads (05 Design 7) | never runs: the stub block does not pass through `linkObject` |

So the rewrite is a no-op for the data unit by construction, and step 4 checks it on the real
data object. It still runs on it: a future change that put a TLS reference there is then
rewritten if it has the accepted form, or refused with the object named, never linked wrong. The
stub block is outside the rewrite's reach by construction; step 4 checks only that 05's dump of it
is raw bytes, not an object.

The rewrite runs on whichever compile thread links the object (contract 3.5). Links are
serialised (05 Design 9: `linkAndPublish` holds `linkMutex_` across `linkObject`), so one
object's rewrite never overlaps another's link; the rewrite is in any case a pure function of
its buffer (no shared state, no allocation on the Elm heap), takes no lock of its own, and never
reaches a GC safepoint (M33e). Under 06, units are lowered ahead on speculative threads but linked
only on their first call (M34), so the rewrite always runs inside the parked mutator's pause.

### The access form the rewriter accepts, and nothing else

For each relocation of an ELF64 x86-64 object (`SHT_RELA` sections; `sh_info` gives the patched
section):

1. If its symbol's name is `eco_tl_bump_state` or `eco_tl_root_sp`, it must be accepted by all of
   the following, or the object is refused:
   - type `R_X86_64_GOTTPOFF` (22);
   - addend −4;
   - `r_offset >= 3`;
   - the patched section's bytes at `r_offset-3 .. r_offset-1` are a REX.W prefix with no X and no
     B bit (`(b0 & 0xFA) == 0x48`, that is `0x48` or `0x4C`), opcode `0x8B`, and a ModRM with
     mod 00 and rm 101 (`(b2 & 0xC7) == 0x05`, RIP-relative). This is
     `movq disp(%rip), %reg` with any of the 16 destination registers.

   An accepted entry's type becomes `R_X86_64_GOTPCREL` (9); its symbol index and addend are
   unchanged.
2. Any other relocation whose symbol is `STT_TLS`: refused. This includes `TPOFF32/64`,
   `DTPOFF*`, `DTPMOD64`, `TLSGD`, `TLSLD`, `TLSDESC*`, and `CODE_4_GOTTPOFF` (44) and
   `CODE_6_GOTTPOFF` (50), the APX forms.
3. Any symbol table entry that *defines* one of the two names, or any `STT_TLS` symbol other than
   the two names: refused.

The refusal text names the object, the relocation type
(`object::getELFRelocationTypeName(ELF::EM_X86_64, type)`) or the section, the symbol and the
offset:

```
object '<id>': unsupported thread-local reference: <type> against '<sym>' at <section>+0x<off>
```

The rewriter never guesses. A buffer that is not ELF64 little-endian x86-64, or an object with no
reference to either name and no `STT_TLS` symbol, comes back unchanged and uncopied (the same
`unique_ptr`). Otherwise the copy is a `WritableMemoryBuffer::getNewUninitMemBuffer(size, id)`
holding the input bytes with the patched `r_info` low words.

Why the rewrite keeps the meaning: both types mean "the PC-relative displacement of this
symbol's GOT slot". They differ only in what the slot holds, the TP offset or the symbol's
address. Because the symbol's "address" is defined to be the TP offset, the loaded value is the
same. Even if a linker later relaxed `mov GOT(%rip)` to `lea sym(%rip)` or `mov $imm`, it would
still produce the symbol's value, which is the offset. JITLink never relaxes `GOTPCREL` anyway.

### The header (no include cycle)

`EcoJIT.h` needs `HostTlsOffsets` for its options; `decideHostTls` needs `EcoJITOptions`. So
`EcoJitTls.h` defines the struct and forward-declares the options; `EcoJIT.h` includes it.

```cpp
// runtime/src/jit/EcoJitTls.h (new). Inline TLS for JIT code (plans/eco-run-jit-12-tls-fast-paths.md,
// CGEN_104 JitHostTls).
#ifndef ECO_JIT_TLS_H
#define ECO_JIT_TLS_H

#include "llvm/Support/Error.h"
#include "llvm/Support/MemoryBuffer.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace eco { struct EcoJITOptions; }

namespace eco::jit {

// The static-TLS offsets of the two words, relative to the thread pointer (%fs:0).
struct HostTlsOffsets {
    int64_t bumpState = 0;   // eco_tl_bump_state
    int64_t rootSp = 0;      // eco_tl_root_sp
};

// The host executable's own initial-exec offsets, or empty where this plan has no form (not
// x86-64 ELF, or a static musl build without ECO_JIT_TLS_MUSL).
std::optional<HostTlsOffsets> hostTlsOffsets();

// Reads only: thread pointer + offset must be each word's address on the calling thread.
llvm::Error checkHostTlsOffsets(const HostTlsOffsets &offsets);

// Rewrites each accepted GOTTPOFF into GOTPCREL (Design, "The access form"); refuses every other
// thread-local reference. Returns the same buffer when there is nothing to rewrite.
llvm::Expected<std::unique_ptr<llvm::MemoryBuffer>>
rewriteInlineTlsRelocations(std::unique_ptr<llvm::MemoryBuffer> object);

// Whether an engine built from `engine` may run inline-TLS objects, and with which offsets.
// `ecoJitTls` is the value of ECO_JIT_TLS (null when unset). `offReason` (optional) gets the
// reason when the result is empty.
std::optional<HostTlsOffsets> decideHostTlsWith(const eco::EcoJITOptions &engine,
                                                const char *ecoJitTls, std::string *offReason);
// decideHostTlsWith(engine, std::getenv("ECO_JIT_TLS"), offReason).
std::optional<HostTlsOffsets> decideHostTls(const eco::EcoJITOptions &engine,
                                            std::string *offReason);

} // namespace eco::jit
#endif
```

### The offset and its check

```cpp
// runtime/src/jit/EcoJitTls.cpp (new; in 05's engine library)
#include "EcoJitTls.h"
#include "EcoJIT.h"
#include "EcoJITLink.h"            // 11: selectJITLinker
#include "EcoTlsSymbols.h"
#include "allocator/RootSet.hpp"
#include "allocator/RuntimeExports.h"

#if defined(__x86_64__) && defined(__ELF__) && !defined(ECO_JIT_TLS_UNVERIFIED_HOST)
#define ECO_JIT_TLS_SUPPORTED 1
static int64_t tpoffBumpState() {   // the static linker's own initial-exec offset
    int64_t o;
    __asm__("movq eco_tl_bump_state@GOTTPOFF(%%rip), %0" : "=r"(o));
    return o;
}
static int64_t tpoffRootSp() {
    int64_t o;
    __asm__("movq eco_tl_root_sp@GOTTPOFF(%%rip), %0" : "=r"(o));
    return o;
}
static uintptr_t threadPointer() {   // %fs:0 holds the thread pointer (TLS variant II)
    uintptr_t t;
    __asm__("movq %%fs:0, %0" : "=r"(t));
    return t;
}
#endif

namespace eco::jit {

std::optional<HostTlsOffsets> hostTlsOffsets() {
#ifdef ECO_JIT_TLS_SUPPORTED
    return HostTlsOffsets{tpoffBumpState(), tpoffRootSp()};
#else
    return std::nullopt;
#endif
}

llvm::Error checkHostTlsOffsets(const HostTlsOffsets &o) {
#ifdef ECO_JIT_TLS_SUPPORTED
    const uintptr_t tp = threadPointer();
    if (tp + o.bumpState != reinterpret_cast<uintptr_t>(&eco_tl_bump_state))
        return llvm::createStringError("eco_tl_bump_state is not at the thread-pointer offset");
    if (tp + o.rootSp != reinterpret_cast<uintptr_t>(&Elm::eco_tl_root_sp))
        return llvm::createStringError("eco_tl_root_sp is not at the thread-pointer offset");
    return llvm::Error::success();
#else
    (void)o;
    return llvm::createStringError("no inline-TLS support on this host");
#endif
}

} // namespace eco::jit
```

There is no mutator-thread check (R10-2, M15). 02 has no hook between `initThread` and
`__eco_init_globals`, and that function already runs inline-TLS code (its unit is lowered up
front, contract 3.1 item 4). A check in the later `beforeMain` would come after the code it
guards. Three facts make it unnecessary:

- The offsets are link-time constants of the host executable.
- `checkHostTlsOffsets` runs on the thread that decides, in the engine set-up, before any unit is
  lowered. The compile threads never run Elm code (M33d), so their own TLS words do not matter.
- T1 proves the offsets equal on a plain thread and on a 64 MiB-stack thread, which is how 02
  creates the program thread.

That the words hold the heap's values is `setThreadHeap`'s contract (the only writer), the same
contract AOT code relies on.

### Where the decision is made

`decideHostTlsWith(engine, ecoJitTls, offReason)` applies these rules in order:

1. `ecoJitTls` is exactly `"0"`: off, reason `ECO_JIT_TLS=0`.
2. `selectJITLinker(engine.linker)` fails: off, reason its error text (consumed). It returns
   `RuntimeDyld`: off, reason `linker is RuntimeDyld`.
3. `hostTlsOffsets()` is empty: off, reason `not supported on this host`. This covers macOS,
   Windows, and static musl unless the build sets `ECO_JIT_TLS_MUSL=ON`.
4. `checkHostTlsOffsets` fails: off, reason its message.
5. Otherwise: the offsets.

Rules 3 and 4 are computed once per process (a function-local `static const` holding the offsets
or the reason; C++ makes its initialisation thread-safe). Rules 1 and 2 are evaluated on every
call: `ECO_JIT_TLS` and `ECO_JIT_LINKER` are not changed by any eco code, so every call in a
process gives the same answer. The explicit `ecoJitTls` parameter lets T1 test rule 1 without
`setenv`.

05's engine set-up, `eco::jit::loadProgram` (`EcoProgramLoader.cpp`), is the only place that
turns the decision into objects and an engine, so `eco-run` (through 07's `prepareProgram`),
`EcoRunner` and `ecoc -emit=jit` share it. It runs once per run, at 05 Design 2 steps 4-5, before
`EcoJIT::create` and hence before the stub block, the data unit and any unit. Its two results
hold for every unit lowered later:

- where it builds the `eco::ObjectLoweringOptions` it hands to `LazyEngine::create` (`lo`
  below): `lo.jitInlineTls = decideHostTls(options.engine, nullptr).has_value();`;
- where it copies `LoadOptions::engine` into the `EcoJITOptions` it passes to `EcoJIT::create`
  (`engine` below): `engine.hostTls = decideHostTls(engine, nullptr);`.

Each place calls the function itself, so if 13 builds `ObjectLoweringOptions` without an engine
(13's per-unit key needs the lowering options), it calls the same function and reads its
`has_value()`. A unit lowered on a compile thread reads only `request.lowering.jitInlineTls`;
nothing decides per unit. Right after both are set, `loadProgram` checks they agree:
`lo.jitInlineTls != engine.hostTls.has_value()` is a `LoweringError(LoweringStage::Symbols,
"jitInlineTls and EcoJITOptions::hostTls disagree")` (impossible by construction; the check
guards a later edit that sets one without the other, which on RuntimeDyld would mis-link
silently, since 05 has no TLS refusal).

### Lowering: a field, not a flavour change

`eco::ObjectLoweringOptions` gains `bool jitInlineTls = false;`. It is honoured only for
`flavour == Jit`, and it is an error for `Linker` (which is always inline). `UnitRequest` needs no
field of its own: it carries the options as `request.lowering`. In `lowerUnitModule`, the row
`inlineTls | false` of 05's job table (Design 5 step 3) becomes:

```cpp
job.inlineTls = request.lowering.jitInlineTls;   // CGEN_103; true only under CGEN_104
```

and its first statement refuses the invalid pair:

```cpp
if (request.lowering.flavour == eco::ObjectFlavour::Linker && request.lowering.jitInlineTls)
    return llvm::make_error<eco::LoweringError>(eco::LoweringStage::Backend,
                                                "jitInlineTls applies to the Jit flavour only");
```

With it true, a unit's job takes the same TLS paths as an AOT partition's job: the four
`allowTls` arguments of `runEcoBackend` ("Current state") see `true`. The unit object still
differs from any AOT object in everything else the lazy flavour does (renamed bodies, stubs,
declared data, the unit cut; contract 3.4, M33j), so there is no identity to check; step 4 checks
the TLS relocations themselves. Changing the flavour to `Linker` was rejected: the flavour
carries more than TLS (05's CGEN_103: `dwarfUnwindAlways` on Apple, the renaming and hidden
declarations of CGEN_106), and AOT must stay byte-unchanged (M33j).

### `EcoJIT` changes (05's class, 11's options)

- `EcoJITOptions` gains `std::optional<eco::jit::HostTlsOffsets> hostTls;`.
- `create`: right after the linker is selected (11: `selectJITLinker(options.linker)`), with
  `hostTls` set and the linker not `JITLink`, it returns
  `"EcoJITOptions::hostTls needs the JITLink linker; this engine uses RuntimeDyld"`. Otherwise it
  stores `hostTls_` and composes `objectTransform_` (step 3 gives the code).
- `linkObject` is not edited. On an engine with `hostTls`, 11's `objectTransform_` runs the
  rewrite as `linkObject`'s first statement: the rewriter is then the whole TLS check. 05 has no
  TLS refusal of its own (the pre-lazy `linkerBindsTls()` and `JitObjects/refusesTlsObject` are
  gone), so on every other engine nothing changes: units are lowered with `jitInlineTls = false`
  by the same decision (and `loadProgram`'s agreement check), and carry no TLS relocation (step
  4's call-form count). If one did anyway, JITLink would fail its graph build with `Unsupported
  x86-64 relocation type R_X86_64_GOTTPOFF` (Current state), a link error of that unit (05
  Design 14); RuntimeDyld would mis-link it, which the agreement check exists to prevent.
- `registerSymbols` defines the two names as absolute symbols holding the offsets (step 3 gives
  the code). `loadProgram` calls 03's `registerRuntimeSymbols` at 05 Design 2 step 5, before the
  stub block, the data unit and any unit, so the definitions exist before the first link that
  references them. 03's two missing-name checks never see the names: the up-front check reads the
  MLIR module, which has no TLS global (the backend creates them while lowering a unit), and both
  checks skip thread-local declarations (`collectExternalNames`, 03 step 4).

### GC and correctness

- **HEAP_034** (`invariants.csv:607`): conditions (a)-(d) are about the diamond and liveness,
  which the flavour does not touch. The coherence rule (the word equals what `eco_bump_state()`
  returns; `setThreadHeap` is the only writer) holds because JIT code reads the very word C++
  writes, at the offset the static linker computed.
- **CGEN_074** (`:686`): capacity hoisting makes the same decisions; only `emitBumpStateAddr`
  differs (`EcoBackend.cpp:4800-4803`), exactly as in AOT objects.
- **Root ranges**: inline push and restore check no limit. They rely on `RootSet`'s guarded
  slack, as AOT code does.
- **Frame pointers**: an inlined push removes the call that `EcoBackend.cpp:1127-1160` keys on.
  The JIT then has AOT's frame-pointer placement, which 08's backend check (M27: every function
  with a statepoint has `frame-pointer=all`) already covers.
- **Threads**: only the mutator runs compiled code; the compile threads lower and link but never
  run Elm code (M33d). Other threads have the same offsets and their own (null) words.
- **The resolver** (contract 3.2, M33e): a first call parks the mutator in `eco_jit_resolve`
  until the unit is published; the parked caller's TLS words are untouched (no collection, no
  `setThreadHeap`), so the new unit's inline loads read the same words the caller's code did.

### Platforms

| platform | form | what a host build must check before switching to inline TLS |
|---|---|---|
| Linux x86-64 glibc | inline (JITLink, both conditions GO) | — (spikes and T1-T3 here) |
| Linux x86-64 static musl | call form until `ECO_JIT_TLS_MUSL=ON` is proven | step 7: in the release image with `-DECO_JIT_TLS_MUSL=ON`, `eco-run --verbose` prints `TLS fast paths: on` (so `checkHostTlsOffsets` passed in the static binary), 07's smoke program gives the native output, and 11's three decode programs pass under `ECO_GC_WALK_CHECK=1`. Then a follow-up flips the default |
| macOS arm64 | call form (`hostTlsOffsets()` is empty: not ELF) | no form exists. A follow-up plan would hand the JIT the host's TLV *descriptor* addresses (AOT code calls the TLV thunk too, so the gain would be call against call) and needs T1-T3 equivalents on a Mac |
| Windows | call form (RuntimeDyld; `eco run` enabled by M31 U2, unverified) | — |

The TLS form does not depend on the lowering mode: lazy (Linux x86-64, M33c) and eager
(`--eager`, and on macOS and Windows in this series) lower the same units with the same
`jitInlineTls`.

## Implementation steps

The tree builds and the existing tests pass after every step. Logs go under `/tmp/eco-jit-10/`
(`mkdir -p /tmp/eco-jit-10 && cd /tmp/eco-jit-10 && ulimit -c 0` first). Each test command runs
once, and only one test binary of the build tree runs at a time. Read each log's own totals and
`grep FAIL`; do not rely on the exit status alone. Variables:
`B=/work/build; C=$B/runtime/src/codegen; WS=$B/test/eco-system/eco-stuff/mlir/WebSocketSmokeTest.mlir`
(the input 05 and 11 use; it exists after a `build/test/test` run).

### Step 0: the decision (no product code)

1. **Condition 1.** Read 11's front matter and its step 0 record. If 11 is NO-GO: go to item 5
   with the reason `11 NO-GO (M21): inline TLS needs JITLink`.
2. **Condition 2: run 01's sessions** on the day's tree (01's item 9, row 12), with nothing
   else running:

   ```sh
   cd /work
   local-dev/bench-run-history/bin/peak.sh --set=all --engines=aot,aot-notls tls-probe 2>&1 | tee /tmp/eco-jit-10/s0-peak.txt
   local-dev/bench-run-history/bin/compare.py rules --peak-tls=<run-id> 2>&1 | tee /tmp/eco-jit-10/s0-rules.txt
   ```

   With a bootstrap of the current tree (do not start one for this plan):

   ```sh
   local-dev/bench-history/bin/selfbuild.sh --no-build tls-base 2>&1 | tee /tmp/eco-jit-10/s0-sb-base.txt
   local-dev/bench-run-history/bin/tls-selfbuild.sh tls-off 2>&1 | tee /tmp/eco-jit-10/s0-sb-off.txt
   local-dev/bench-run-history/bin/compare.py rules --peak-tls=<id> --selfbuild-base=<id> \
     --selfbuild-tls=<id> 2>&1 | tee /tmp/eco-jit-10/s0-rules.txt
   ```

   **The switches are checked by 01's `peak.sh`.** An `aot-notls` build with fewer than 1,000
   `call ... <eco_bump_state>` sites is not recorded. On 2026-12-14 Bench had 0 with the fast
   paths on, and 9,947 and 11,240 with them off. The bump-state count is the structural check
   (R10-1). The push and point counts are not checked: they are tens per program, and the
   runtime's own C++ calls leave a few in every `aot` binary.
3. **R-12 (M13)**, as `compare.py rules` prints it:
   - **GO** if the all-workload geomean of `aot-notls / aot` is ≥ 1.03 (same `ok` workloads), or
     the TLS-off self-build median is ≥ 3 % above the same tree's base session.
   - Otherwise **NO-GO**.
   - `not evaluated` when the suite arm does not fire and there is no self-build pair (M12).
4. Record in this plan (new section "Results", above "Tests"): 11's verdict, the run ids, the
   suite geomean, the per-category ratios (reported, not deciding), the self-build pair or "no
   bootstrap", the verdict, and the two caveats from Goal. GO: continue with step 1.
5. **NO-GO** (from item 1 or 3):
   - this plan's front matter becomes
     ```yaml
     status: abandoned
     updated: <today>
     ```
     and a line under the title: `NO-GO <today>: <reason>` (`11 NO-GO (M21): inline TLS needs
     JITLink`, or `R-12 NO-GO: suite geomean <g>, self-build <+x % | no bootstrap>`);
   - in `plans/eco-run-jit.md`, Part 4 table, row 12: the kind cell `measured first` becomes
     `measured first: NO-GO <today> (<reason>)`; in 3.6 item 6 the sentence `Expected outcome:
     NO-GO.` becomes `Outcome: NO-GO <today> (<reason>); JIT objects keep the call form.`; in
     "Open decisions for the user", item 10 gains `Decided: dropped (NO-GO <today>).`;
   - step 10's commit message (NO-GO form); stop.
6. **`not evaluated`:** front matter `status: partial`, `updated: <today>`,
   `remaining: "step 0: R-12 self-build arm (needs a bootstrap of the current tree)"`; the index
   row 12's kind cell becomes `measured first: R-12 not evaluated <today> (needs a bootstrap)`;
   step 10's commit message (NO-GO form, subject `Record sub-plan 12's step 0 as not evaluated`);
   stop. The step is repeated after the user's next bootstrap.

### Step 1: shared TLS names

Files: new `runtime/src/codegen/EcoTlsSymbols.h`; `runtime/src/codegen/EcoBackend.cpp`.

Before editing, capture today's objects:

```sh
cd /tmp/eco-jit-10 && mkdir -p s1-before s1-after && export ECO_SPLIT_MIN_FUNCS=16
cmake --build $B --target eco-boot-native 2>&1 | tee s1-build0.txt
for d in s1-before; do
  $C/eco-boot-native $WS -emit=obj -O=2 -o $d/unsplit.o --split-codegen=1
  $C/eco-boot-native $WS -emit=obj -O=2 -o $d/ecosplit.o --split-codegen=4 --parallel-opt=cgu
done 2>&1 | tee s1-before.txt
```

The header:

```cpp
// The thread-local words compiled code may reference with inline TLS (CGEN_104 JitHostTls).
#ifndef ECO_TLS_SYMBOLS_H
#define ECO_TLS_SYMBOLS_H
#include <array>
namespace eco {
inline constexpr const char *kTlsBumpStateName = "eco_tl_bump_state";
inline constexpr const char *kTlsRootSpName = "eco_tl_root_sp";
inline constexpr std::array<const char *, 2> kInlineTlsSymbols = {kTlsBumpStateName,
                                                                   kTlsRootSpName};
} // namespace eco
#endif
```

`EcoBackend.cpp` includes it; `getOrCreateBumpStateTls` (today `:1452`, `:1457`) and
`getOrCreateRootSpTls` (`:1768`, `:1773`) use `eco::kTlsBumpStateName` and
`eco::kTlsRootSpName` instead of the string literals.

Check:

```sh
cmake --build $B --target eco-boot-native 2>&1 | tee s1-build.txt
$C/eco-boot-native $WS -emit=obj -O=2 -o s1-after/unsplit.o --split-codegen=1
$C/eco-boot-native $WS -emit=obj -O=2 -o s1-after/ecosplit.o --split-codegen=4 --parallel-opt=cgu
for f in s1-before/*; do cmp $f s1-after/$(basename $f) || echo "DIFF $f"; done | tee s1-cmp.txt
```

Expected: `s1-cmp.txt` is empty (the pre-lazy 05 step 0 showed these `.o` files deterministic; AOT objects are unchanged by the lazy engine, M33j).

### Step 2: `EcoJitTls` (offsets, check, rewriter, decision)

Files: new `runtime/src/jit/EcoJitTls.{h,cpp}`; `runtime/src/codegen/CMakeLists.txt`; top-level
`CMakeLists.txt`; new `test/codegen/TlsOffsetsTest.{hpp,cpp}`,
`test/codegen/TlsRelocRewriteTest.{hpp,cpp}`; `test/main.cpp`; `test/CMakeLists.txt`.

1. The header is Design's "The header" verbatim; the `.cpp` holds Design's "The offset and its
   check" code plus:
   - `rewriteInlineTlsRelocations` per "The access form": `object::ELF64LEFile::create(
     buf->getBuffer())`; if that fails, or `e_machine != EM_X86_64`, return `buf` unchanged
     (consume the error); walk `sections()`, for each `SHT_RELA` section `relas(sec)` with the
     linked symbol table (`sh_link`) and `symbols(symtab)`; collect the byte offsets of the
     `r_info` words to patch; if none and no refusal, return `buf`; otherwise copy into
     `WritableMemoryBuffer::getNewUninitMemBuffer(size, buf->getBufferIdentifier())` and patch
     the low 32 bits of each collected `r_info` to 9.
   - `decideHostTlsWith` and `decideHostTls` per "Where the decision is made".
2. CMake:
   - top-level `CMakeLists.txt`, right after the `if(ECO_STATIC_MUSL) ... endif()` block that
     follows `option(ECO_STATIC_MUSL ...)` (`:221`):

     ```cmake
     # Let a static musl JIT host use inline TLS (plans/eco-run-jit-12-tls-fast-paths.md, step 7).
     option(ECO_JIT_TLS_MUSL "Let a static musl JIT host use inline TLS" OFF)
     ```

   - `runtime/src/codegen/CMakeLists.txt`: add `../jit/EcoJitTls.cpp` to the sources of 05's
     engine library `EcoProgramLoader` (05 step 3: every `runtime/src/jit/` file goes there),
     next to 11's `EcoJITLink.cpp`. After that target's other settings:

     ```cmake
     if(ECO_STATIC_MUSL AND NOT ECO_JIT_TLS_MUSL)
         target_compile_definitions(EcoProgramLoader PRIVATE ECO_JIT_TLS_UNVERIFIED_HOST=1)
     endif()
     ```

     `EcoJitTls.cpp` includes `allocator/...` headers through `EcoProgramLoader`'s include of
     `runtime/src` (05 step 3 copies the archived 05's include block; if it has no such include,
     add `target_include_directories(EcoProgramLoader PRIVATE ${CMAKE_SOURCE_DIR}/runtime/src)`).
3. Suites `TlsOffsets` (T1) and `TlsRelocRewrite` (T2) (Tests). Each `.hpp` declares
   `void registerTlsOffsetsTests(Testing::TestSuite &suite);` (and `registerTlsRelocRewriteTests`)
   after `#include "../TestSuite.hpp"`, as `RuntimeSymbolMapTest.hpp` does. In `test/main.cpp`:
   the includes beside `#include "codegen/RuntimeSymbolMapTest.hpp"` (`:55`), the suites beside
   `runtimeSymbolMapTests` (`:1289-1290`), and `suite.add(std::move(...))` beside `:1576`. In
   `test/CMakeLists.txt`, the two `.cpp` files beside `codegen/RuntimeSymbolMapTest.cpp` (`:146`);
   the list is explicit, so no reconfigure is needed.

Check:

```sh
cmake --build $B --target test 2>&1 | tee /tmp/eco-jit-10/s2-build.txt
$B/test/test --filter Tls 2>&1 | tee /tmp/eco-jit-10/s2-tls.txt
```

T1 and T2 pass; nothing else calls the code yet.

### Step 3: `EcoJIT` takes the offsets

Files: `runtime/src/jit/EcoJIT.{h,cpp}` (05's and 11's code); new
`test/codegen/TlsJitLinkTest.{hpp,cpp}`; `test/main.cpp`; `test/CMakeLists.txt`.

1. `EcoJIT.h`: `#include "EcoJitTls.h"`; in `struct EcoJITOptions`, after 11's `linkPlugins`:

   ```cpp
       // Thread-pointer offsets of the host's TLS words, for objects lowered with inline TLS
       // (CGEN_104). Set only by eco::jit::loadProgram from eco::jit::decideHostTls, and by
       // tests. Needs the JITLink linker; create() fails otherwise.
       std::optional<eco::jit::HostTlsOffsets> hostTls;
   ```

   In `class EcoJIT`, private: member `std::optional<eco::jit::HostTlsOffsets> hostTls_;` (after
   11's `objectTransform_`). Nothing replaces a TLS refusal: 05 has none (Design, "`EcoJIT`
   changes").

2. `EcoJIT::create` (`EcoJIT.cpp`): right after 11's `selectJITLinker(options.linker)` has
   given the linker and before the slab is created:

   ```cpp
   if (options.hostTls && kind != eco::jit::JITLinkerKind::JITLink)
       return makeStringError("EcoJITOptions::hostTls needs the JITLink linker; this engine "
                              "uses RuntimeDyld");
   ```

   and replace the statement where 11 stores `options.objectTransform` in
   `engine->objectTransform_` by:

   ```cpp
   engine->hostTls_ = options.hostTls;
   if (options.hostTls) {
       // CGEN_104: the TLS rewrite runs after the caller's transform, first in linkObject.
       engine->objectTransform_ =
           [user = options.objectTransform](std::unique_ptr<llvm::MemoryBuffer> object)
               -> llvm::Expected<std::unique_ptr<llvm::MemoryBuffer>> {
           if (user) {
               auto transformed = user(std::move(object));
               if (!transformed)
                   return transformed.takeError();
               object = std::move(*transformed);
           }
           return eco::jit::rewriteInlineTlsRelocations(std::move(object));
       };
   } else {
       engine->objectTransform_ = options.objectTransform;
   }
   ```

   (`kind` is the name 11 gives the selected linker in `create`; use 11's name if it differs.)
3. `EcoJIT::registerSymbols` (03's body as 05 extended it): right after
   `SymbolMap map = symbolMap(mangle);` and before the missing-name loops:

   ```cpp
   if (hostTls_) {   // CGEN_104: the two words as absolute symbols holding their TP offsets
       const std::pair<const char *, int64_t> words[] = {
           {eco::kTlsBumpStateName, hostTls_->bumpState},
           {eco::kTlsRootSpName, hostTls_->rootSp}};
       for (const auto &[name, offset] : words) {
           SymbolStringPtr key = mangle(name);
           if (map.count(key))
               return makeStringError(std::string("thread-local name in the JIT symbol table: ") +
                                      name);
           map[key] = ExecutorSymbolDef(ExecutorAddr(static_cast<uint64_t>(offset)),
                                        JITSymbolFlags::Exported | JITSymbolFlags::Absolute);
       }
   }
   ```

   `EcoJIT.cpp` includes `EcoTlsSymbols.h` (`runtime/src/codegen` is on `EcoProgramLoader`'s
   include path through `EcoNativeDriverStatic`, 05 step 3; UNVERIFIED until 05 lands: if not,
   include it as `"../codegen/EcoTlsSymbols.h"`).
4. Suite `TlsJitLink` (T3), registered as in step 2.

Check:

```sh
cmake --build $B --target test 2>&1 | tee /tmp/eco-jit-10/s3-build.txt
$B/test/test --filter Tls 2>&1 | tee /tmp/eco-jit-10/s3-tls.txt
$B/test/test --filter JitObjects 2>&1 | tee /tmp/eco-jit-10/s3-jitobjects.txt
$B/test/test --filter JitObjectEvents 2>&1 | tee /tmp/eco-jit-10/s3-events.txt
$B/test/test --filter JitLink 2>&1 | tee /tmp/eco-jit-10/s3-jitlink.txt
```

`Tls*` all pass. `JitObjects` (05), `JitObjectEvents` and `JitLink` (11) have the totals 05 and 11 recorded; 11's
`JitObjectEvents/objectTransform` still passes, because its engines have no `hostTls`.

### Step 4: the engine lowers every unit with inline TLS

Files (all 05's): `runtime/src/codegen/EcoObjectLowering.h` (`ObjectLoweringOptions`),
`runtime/src/codegen/EcoUnitLowering.cpp` (`lowerUnitModule`), `runtime/src/jit/EcoProgramLoader.cpp`
(`loadProgram`), `runtime/src/codegen/EcoNativeLowerCheck.cpp` (the dump tool); this plan's
`test/codegen/TlsJitLinkTest.cpp` (one more case).

1. `eco::ObjectLoweringOptions`, after its last field (05 step 2 item 4 gives `optLevel`,
   `flavour`, `unitMaxOps`, `verbose`):

   ```cpp
       // CGEN_104: the Jit flavour with inline TLS, as eco::jit::decideHostTls allows (sub-plan
       // 12). An error with the Linker flavour, which is always inline. One value per run.
       bool jitInlineTls = false;
   ```

   `UnitRequest` is not edited (it holds the options as `lowering`). In `lowerUnitModule`: the
   Linker-flavour refusal as its first statement and `job.inlineTls =
   request.lowering.jitInlineTls;` in place of the job table's `false` (Design, "Lowering").
2. `EcoProgramLoader.cpp` includes `EcoJitTls.h`. In `loadProgram`, where it builds the
   `ObjectLoweringOptions lo` for `LazyEngine::create`: `lo.jitInlineTls =
   decideHostTls(options.engine, nullptr).has_value();`. Where it copies `options.engine` into the
   `EcoJITOptions engine` it passes to `EcoJIT::create` (05 Design 2 step 5): `engine.hostTls =
   decideHostTls(engine, nullptr);`, then the agreement check (Design, "Where the decision is
   made"). Both before `EcoJIT::create`, so before the stub block and the data unit.
3. `eco-native-lower-check` (`<in.mlir> -O<l> --out=<dir> [--unit-max-ops=<n>] [--units=<k,...>]`,
   05 step 6, which already reserves the flag's name): `--jit-inline-tls` sets the tool's
   `ObjectLoweringOptions::jitInlineTls = true` (the tool links nothing, so it does not call
   `decideHostTls`); the usage text lists it.
4. `TlsJitLink/linkerFlavourRefused` (T3): `eco::lowerUnitModule` on a one-function LLVM-dialect
   module parsed from a string, with `request.lowering = {.optLevel = 0, .flavour = Linker,
   .jitInlineTls = true}`, returns an error whose text is `jitInlineTls applies to the Jit
   flavour only`.

Check (structural: the TLS relocations of real lazy-flavour objects; there is no identity with
`eco make` objects to check, contract 3.4, M33j). The dump folder holds `unit-<k>.o` per unit,
`data.o` and the stub block as `stubs.bin` and `stubs.txt` (05 steps 6 and 9). `cls.sh` (in
`/tmp/eco-jit-10/`) counts each object's `R_X86_64_GOTTPOFF` relocations and its relocations
against `eco_bump_state`:

```sh
cd /tmp/eco-jit-10
cat > cls.sh <<'SH'
#!/bin/sh
# usage: cls.sh <dir>; one line per object: kind name gottpoff bump_state_refs
for f in "$1"/unit-*.o "$1"/data.o; do
  case "$(basename "$f")" in data.o) k=data;; *) k=unit;; esac
  r=$(/opt/llvm-mlir/bin/llvm-readelf -r "$f")
  g=$(printf '%s\n' "$r" | grep -c 'R_X86_64_GOTTPOFF')
  b=$(printf '%s\n' "$r" | grep -c ' eco_bump_state')
  echo "$k $(basename "$f") $g $b"
done
SH
cmake --build $B --target eco-native-lower-check test 2>&1 | tee s4-build.txt
L=$C/eco-native-lower-check
$L $WS -O2 --out=jtls --jit-inline-tls 2>&1 | tee s4-dump-tls.txt
$L $WS -O2 --out=jcall 2>&1 | tee s4-dump-call.txt
sh cls.sh jtls | tee s4-tls.txt; sh cls.sh jcall | tee s4-call.txt
awk '$1 == "unit" { u++; g += $3; b += $4 } $1 != "unit" { o += $3 }
     END { print "units", u, "gottpoff", g, "bump_state", b, "other_gottpoff", o }' s4-tls.txt
awk '$1 == "unit" { u++; g += $3; b += $4 } $1 != "unit" { o += $3 }
     END { print "units", u, "gottpoff", g, "bump_state", b, "other_gottpoff", o }' s4-call.txt
grep -c '^data ' s4-tls.txt
/opt/llvm-mlir/bin/llvm-readelf -h jtls/stubs.bin > s4-stubs.txt 2>&1; echo "rc $?" >> s4-stubs.txt
$B/test/test --filter TlsJitLink 2>&1 | tee s4-t3.txt
ECO_JIT_LINKER=jitlink $B/test/test --filter elm-core/ 2>&1 | tee s4-elmcore.txt
```

Expected:

- inline TLS (`s4-tls.txt`): `gottpoff` above 0 summed over the units, `bump_state` 0 (no unit
  calls `eco_bump_state`: every allocation reads the TLS word, as `aot` binaries do with 0 such
  calls, 01's `peak.sh` check), `other_gottpoff` 0;
- call form (`s4-call.txt`): `gottpoff` 0, `bump_state` above 0, `other_gottpoff` 0;
- one `data` line in `s4-tls.txt`, with 0 and 0: the data unit carries no TLS relocation;
- `s4-stubs.txt` has a non-zero `rc` (`stubs.bin` is not an ELF object: the stub block is raw
  bytes with no relocation, Design, "Which objects carry TLS references");
- `s4-t3.txt`: every `TlsJitLink` case passes, `linkerFlavourRefused` included;
- `elm-core/` has the totals 11 recorded under JITLink (its JIT E2E now runs inline TLS in every
  unit).

### Step 5: `eco-run --verbose` reports the form

File: `runtime/src/jit/EcoRunDriver.cpp` (07). In `eco::run::prepareProgram`, right after 11's
`eco-run: JIT linker: ...` line (11 step 1 item 8) and under the same `--verbose` test.
`decideHostTls` is deterministic within a process (Design), so this call gives the answer
`loadProgram` acted on, whether it is printed before or after `loadProgram` returns:

```cpp
std::string reason;
if (eco::jit::decideHostTls(lo.engine, &reason))   // 07's LoadOptions lo
    llvm::errs() << "eco-run: TLS fast paths: on\n";
else
    llvm::errs() << "eco-run: TLS fast paths: off (" << reason << ")\n";
```

Check (an elm-core program that allocates and prints, written by step 4's `elm-core/` run):

```sh
cmake --build $B --target eco-run 2>&1 | tee /tmp/eco-jit-10/s5-build.txt
P=$B/test/elm-core/eco-stuff/mlir/ListRangeTest.mlir
ECO_JIT_LINKER=jitlink $C/eco-run --verbose $P > /tmp/eco-jit-10/s5-on.out 2>&1; echo "rc $?" >> /tmp/eco-jit-10/s5-on.out
ECO_JIT_LINKER=jitlink ECO_JIT_TLS=0 $C/eco-run --verbose $P > /tmp/eco-jit-10/s5-off.out 2>&1; echo "rc $?" >> /tmp/eco-jit-10/s5-off.out
ECO_JIT_LINKER=rtdyld $C/eco-run --verbose $P > /tmp/eco-jit-10/s5-rtdyld.out 2>&1; echo "rc $?" >> /tmp/eco-jit-10/s5-rtdyld.out
grep -h "TLS fast paths\|range\|^rc" /tmp/eco-jit-10/s5-*.out
```

Expected:

- `s5-on.out`: `eco-run: TLS fast paths: on`;
- `s5-off.out`: `eco-run: TLS fast paths: off (ECO_JIT_TLS=0)`;
- `s5-rtdyld.out`: `eco-run: TLS fast paths: off (linker is RuntimeDyld)`. If 11's step 7 has
  already made `rtdyld` an error on POSIX, instead `rc 125` and `ECO_JIT_LINKER=rtdyld was
  removed on this platform`;
- every log that ran has the three lines `range1: [1,2,3,4,5]`, `range_empty: []`,
  `range_single: [3]` (the program's `CHECK` lines) and `rc 0`.

### Step 6: gates (M8, 08's A2)

Under `ECO_JIT_LINKER=jitlink`, unless 11 step 5 has already made JITLink the Linux default. Each
command once, in this order, one test binary at a time:

```sh
cd /tmp/eco-jit-10 && export ECO_JIT_LINKER=jitlink
$B/test/test 2>&1 | tee s6-test.txt
$B/test/stress-test 2>&1 | tee s6-stress.txt
ECO_HEAP_CONFIG=/work/test/support/heap-tiny-nursery.json $B/test/stress-test 2>&1 | tee s6-tiny.txt
cmake --build $B --target run-eco-run-tests 2>&1 | tee s6-eco-run.txt
ECO_JIT_TLS=0 $B/test/test --filter elm-core/ 2>&1 | tee s6-calls.txt
ECO_JIT_EAGER=1 $B/test/test --filter elm-core/ 2>&1 | tee s6-eager.txt
ECO_JIT_UNIT_MAX_OPS=0 $B/test/test --filter elm-core/ 2>&1 | tee s6-small-units.txt
ECO_GC_WALK_CHECK=1 $B/test/test --filter elm-bytes/ 2>&1 | tee s6-walkcheck.txt
unset ECO_JIT_LINKER
```

`s6-eager.txt` is the `--eager` control (every unit linked before `main`, so every rewrite
happens before the guest starts); `s6-small-units.txt` lowers nearly every function as its own
unit, so the rewrite runs on as many small objects as the suite has functions, each on a compile
thread while the mutator waits (`ECO_JIT_UNIT_MAX_OPS=0`, one function per unit, M35d; 10's
leg uses the same value).

On the user's go only (Gate B2, index "Rules for every sub-plan"):

```sh
ECO_JIT_LINKER=jitlink cmake --build $B --target run-jit-run-e2e 2>&1 | tee /tmp/eco-jit-10/s6-parity.txt
```

Expected:

- Every log's totals equal 11's step 2 totals under JITLink.
- `s6-calls.txt`, `s6-eager.txt` and `s6-small-units.txt` equal `s4-elmcore.txt`'s totals (the
  call form, the eager control and one function per unit all still work).
- `grep -c "stack walk check" s6-walkcheck.txt` prints 0.

Then the compiler-sized run, as 11's step 3 (needs the bootstrap outputs
`$B/compiler/build-kernel/bin/eco` and `eco-compiler-boot.mlir` and an `ECO_GC_STATS` build), in
`/work/examples/benchmarks`, alone on the machine:

```sh
cd /work/examples/benchmarks
LP="--local-package eco/system=/work/system-kernel --local-package eco/experimental=/work/experimental-kernel"
ECO_JIT_LINKER=jitlink /usr/bin/time -v $C/eco-run -O2 --program-name=eco \
  $B/compiler/build-kernel/bin/eco-compiler-boot.mlir -- make src/Bench.elm --optimize $LP \
  --output=/tmp/eco-jit-10/bench-jit.mlir 2>&1 | tee /tmp/eco-jit-10/s6-compiler-jit.txt
/usr/bin/time -v $B/compiler/build-kernel/bin/eco make src/Bench.elm --optimize $LP \
  --output=/tmp/eco-jit-10/bench-aot.mlir 2>&1 | tee /tmp/eco-jit-10/s6-compiler-aot.txt
cmp /tmp/eco-jit-10/bench-jit.mlir /tmp/eco-jit-10/bench-aot.mlir && echo SAME | tee -a /tmp/eco-jit-10/s6-compiler-jit.txt
```

PASS if both exit 0, `SAME` is printed, and 08's A2 holds on the two `Stack walk (HEAP_101):`
blocks at the end of the logs: `eco-run`'s `time per walk: mean` is at most 1.25 × the
executable's, and `eco-run`'s `public unwinder lookups:` is `0 (failed 0)`.

Without a bootstrap the run is `not evaluated`; step 9 then sets `partial` with
`remaining: "step 6 compiler-sized run"`.

For information only (not a gate):

```sh
cd /work && local-dev/bench-run-history/bin/peak.sh --engines=eco-run tls-jit 2>&1 | tee /tmp/eco-jit-10/s6-peak.txt
local-dev/bench-run-history/bin/compare.py peak <new> eco-run aot-notls --base-run <step-0 id> 2>&1 | tee /tmp/eco-jit-10/s6-peak-cmp.txt
```

This gives the JIT-measured gain against step 0's proxy; record it under "Results".

### Step 7: static musl (the user runs the Docker build)

File: `docker/static-build.Dockerfile`. At the end of the `eco-builder` stage, after 11's step-4
block (which leaves `/tmp/eco-smoke/elmbytes/<t>.mlir`) and 07's step-7 block (which leaves
`/tmp/eco-smoke/jitsmoke/main.mlir` and `aot.out`):

```dockerfile
# Inline TLS in the static musl JIT host (plans/eco-run-jit-12-tls-fast-paths.md, step 7). Last
# in the stage: it rebuilds eco-run with ECO_JIT_TLS_MUSL=ON for the check, then OFF again, after
# the bundle has been packaged.
RUN --mount=type=cache,target=/ccache,sharing=locked \
    cmake -S /eco -B build-static -DECO_JIT_TLS_MUSL=ON \
 && cmake --build build-static --target eco-run \
 && cd /tmp/eco-smoke/jitsmoke \
 && ECO_JIT_LINKER=jitlink /eco/build-static/runtime/src/codegen/eco-run --verbose main.mlir \
      > tls.out 2> tls.err \
 && grep -q "eco-run: TLS fast paths: on" tls.err && cmp aot.out tls.out \
 && cd /tmp/eco-smoke/elmbytes \
 && for t in DecodeInsufficientBytesTest DecodeFailTest DecodeLoopTest; do \
      ECO_JIT_LINKER=jitlink ECO_GC_WALK_CHECK=1 \
        /eco/build-static/runtime/src/codegen/eco-run $t.mlir > $t.tls.out 2>&1 \
      && grep -q "^$t: " $t.tls.out && ! grep -q "stack walk check" $t.tls.out || exit 1; done \
 && cd /eco && cmake -S /eco -B build-static -DECO_JIT_TLS_MUSL=OFF \
 && cmake --build build-static --target eco-run \
 && echo "OK: static musl inline TLS"
```

Check (user, on the host): the Docker build prints `OK: static musl inline TLS`. **UNVERIFIED**
here: no musl toolchain in this container. If it fails, musl stays on the call form (the default)
and the failure is recorded in this plan. Only after it passes does a follow-up change make
`ECO_JIT_TLS_MUSL` default ON.

### Step 8: invariants and comments

1. `design_docs/invariants.csv`: add the CGEN_104 row; make the CGEN_103 and HEAP_034 edits (all
   texts in "Invariants and documentation").
2. Comments in `EcoBackend.cpp`: the sentences that say the JIT cannot use the TLS forms (today
   `:1435-1436`, `:1517-1519`, `:1735-1738`, `:1792-1793`, `:5371-5372`, `:5381-5383`, or 05's
   rewritten text at the same places) say instead: "JIT objects use it only under CGEN_104
   (JitHostTls): JITLink with the host's TP offsets; RuntimeDyld keeps the call."

Check:

```sh
grep -c ";JitHostTls;" /work/design_docs/invariants.csv
awk -F';' '/;JitHostTls;/{print NF}' /work/design_docs/invariants.csv
awk -F';' '/;ObjectFlavour;|;InlineNurseryAllocation;/{print NF}' /work/design_docs/invariants.csv
grep -c -E "cannot resolve|ORC cannot|must be false for JIT" /work/runtime/src/codegen/EcoBackend.cpp
```

These print `1`, `6`, `6` twice, and `0` (today the last grep prints 7: the six sentences of
item 2 on lines `:1435`, `:1518`, `:1519`, `:1736`, `:1792`, `:5371`, `:5382`; or fewer if 05
already rewrote some).

### Step 9: front matter and index

- This plan: `status: done`, `updated: <today>`; or `partial` with `remaining` naming what is
  owed (`step 6 compiler-sized run`, `step 7 static musl Docker check (user)`,
  `step 6 run-jit-run-e2e (user's go)`).
- `plans/eco-run-jit.md`: Part 4 table, row 12, kind cell `measured first` becomes
  `measured first: GO <today>, landed`; 3.6 item 6's `Expected outcome: NO-GO.` becomes
  `Outcome: GO <today>; inline TLS on Linux x86-64 glibc under JITLink.`; the 3.5 rows for 12 lose
  `(GO only)`; "Open decisions for the user" item 10 gains `Decided: GO <today>.`. (The index is
  rewritten for the lazy engine at the end of the 2026-12-15 round; where its wording of these
  places differs, edit the same places in its wording. The same holds for step 0 items 5-6.)

### Step 10: commit message

Write to `/work/commit.txt` per `GITSTYLE.md`: an imperative subject of about 50-70 characters, a
blank line, a body wrapped at 100 columns, one paragraph per logical change. **No**
`Co-Authored-By`, `Claude-Session` or "Generated with" line, and no other tool or assistant
attribution. If `/work/commit.txt` already holds a message for other uncommitted work, append
this one after a line `---` and tell the user.

- GO: subject `Let JIT code use the host's TLS fast paths under JITLink`. Paragraphs: the rewrite
  and its one accepted form; the offsets and the decision (JITLink only, `ECO_JIT_TLS`, musl and
  macOS kept on calls); `jitInlineTls`, one value per run for every unit, and the structural
  check of the unit and data objects; tests and the invariant.
- NO-GO: subject `Record sub-plan 12's NO-GO on JIT TLS fast paths`. One paragraph: the reason
  (11 NO-GO, or R-12's numbers with the run ids); no code changed.

## Results (2026-12-17, `devbox-i5-12600h`, LLVM assertions ON)

**Step 0.** Condition 1: 11 is **GO, provisional** (configuration B; Bench and Hello rows, LLVM
assertions ON; JITLink is the Linux x86-64 default since 2026-12-17; 11's Step 0 record).
Condition 2: R-12 is **GO** by 01's TLS probe `20261216-171317-tls-probe` (`peak.sh --set=all
--engines=aot,aot-notls`): all-workload geomean `aot-notls / aot` **1.039** over 229 `ok`
workloads (bar 1.03); per category (reported, not deciding) alloc 1.022, closure 1.079, kernel
1.037, numeric 1.114; 28 workloads beyond 1.15. Self-build arm: no bootstrap (not evaluated; the
suite arm decides). The two caveats of Goal stand: the JIT does a GOT load where `aot` has an
immediate (over-estimate), and `aot-notls` calls `eco_bump_state` directly where the JIT called
it through the GOT (under-estimate). Verdict: GO; steps 1-9 ran.

**JIT-measured gain (step 6, for information; T-05's run-time arm).** Two `peak.sh
--engines=eco-run,aot,aot-notls` sessions of the jit-core set (26 workloads, `--warmup 1 --runs
5`), the same day, one each, `eco-run` first:

| session | tree | eco-run / aot (T-05 run time, bar 1.10) | eco-run / aot-notls | aot-notls / aot | engine loads at start |
|---|---|---|---|---|---|
| before `20261217-063433-l12-before` (11's tree) | `30beccf3fb35b7cf` | **1.289** FAIL | 1.225 | 1.052 | eco-run 0.06, aot 3.31, aot-notls 3.12 |
| after `20261217-070240-l12-after` (this plan) | `3e8844081962cd27` | **1.162** FAIL | 1.116 | 1.041 | eco-run 0.89, aot 3.91, aot-notls 3.61 |

Per category after (before): alloc 1.146 (1.289), closure 1.162 (1.313), kernel 1.192 (1.248),
numeric 1.150 (1.323). `eco-run` after against `eco-run` before (`compare.py peak <after> eco-run
eco-run --base-run <before>`): geomean **0.917** (alloc 0.921, closure 0.900, kernel 0.970,
numeric 0.858), so the JIT gained 9 % where step 0's proxy predicted 4-5 %; `aot` against `aot`
across the two sessions is 1.017 (unchanged code: the AOT objects are hash-identical), the
sessions' noise. The `aot` engines start at load above 2: the 1-minute average still carries the
`eco-run` engine's own compile threads; both sessions have the same order and the same effect.
T-05's run-time arm still fails (1.162 against 1.10); its lowering arm is not re-measured here
(this plan does not change lowering work). Compiler rows: not evaluated (no bootstrapped `eco`).

## As built (2026-12-17)

Evidence in `/tmp/ecorun/12/` (`legs.log` and `legs/`, `s4-*.txt`, `s5-*.out`, `t123.txt`,
`peak-before.txt`, `peak-after.txt`, `rules-t05.txt`).

### Deviations from the text above

1. **JITLink in this LLVM still rejects `GOTTPOFF`** (checked first: `llc` of an initial-exec load,
   then `llvm-jitlink -noexec`: `Unsupported x86-64 relocation type R_X86_64_GOTTPOFF`), so the
   rewrite design stands as written.
2. **`jitInlineTls` is set in `objectLoweringOptionsFor`**, the one source of the lowering options
   (05's header says so), not in `loadProgram`; `loadProgram` sets `hostTls` from the same
   decision and makes the agreement check before `EcoJIT::create`. `eco-jit-link-bench emit`
   forces `jitInlineTls = false` (its engines link without offsets; the call form keeps its
   measurements comparable with 11's step 0).
3. **The Linker flavour stays inline in `lowerUnitModule`:** `job.inlineTls = flavour == Linker
   || jitInlineTls` (the plan's `= jitInlineTls` would have turned the Linker flavour to calls).
4. **The rewriter also applies to `linkDataObjects`** (11's data slices go through the same
   `objectTransform_`), refuses `SHF_TLS` sections and TLS references in `SHT_REL` sections, and
   accepts only the REX bytes `0x48` and `0x4C` (the plan's mask `0xFA` also let `0x49`/`0x4D`
   through). Relocation rules run before the symbol rules, so a refusal names the relocation type
   where there is one (T2 (iv) names `R_X86_64_TPOFF32`); a definition reads `definition against
   '<sym>' at <section>+0x<off>`. `linkObject`'s own prefix (`<id>: `) is added before the
   rewriter's `object '<id>': ...` text.
5. **`registerSymbols` refuses a symbol table that holds either name** only on an engine with
   `hostTls` (as designed); `tableNames_` does not hold the two names, so 03's checks are
   unchanged.
6. **Tests live in `test/jit/`** (`TlsOffsetsTest.cpp`, `TlsRelocRewriteTest.cpp`,
   `TlsJitLinkTest.cpp`, helpers `TlsTestSupport.hpp`, declared in `JitTests.hpp`), where 11's
   JIT tests and `JitTestSupport.hpp` are, not `test/codegen/`. 17 cases (T1 4, T2 9, T3 4). The
   `Jit` filter now also matches `TlsJitLink/*`: 63 cases (59 + 4).
7. **`eco-run --verbose`** computes its line from the engine's actual linker (`EcoJITOptions` with
   `linker = engine->jit().linker()`); same answer as `loadProgram`'s.
8. **Invariants:** CGEN_104 added (text adapted: `objectLoweringOptionsFor`, the data slices,
   SHF_TLS); CGEN_103 and HEAP_034 edited. HEAP_034 had 18 `;`-fields before this change (eleven
   `;` inside its description); they are now `,`, so the row has six fields. The rest of the file
   still has rows with other than six fields (601 by `awk -F';'`), not touched.
9. **Docs:** `docs/options.md` (`ECO_JIT_TLS`, `ECO_JIT_TLS_MUSL`) and
   `design_docs/theory/backend/native-drivers.md` (one sentence), beyond step 8's comments.

### Acceptance (2026-12-17)

- Step 0 recorded (above). PASS.
- Step 1: AOT objects hash-identical to 11's (`/tmp/ecorun/05/aot-hash.sh`: Bench and HttpEcho,
  open, closed, -O0, -O2, unsplit, owners; `AOT HASHES IDENTICAL`), which covers the plan's `cmp`.
  PASS.
- Step 4 (`eco-native-lower-check` on WebSocketSmokeTest, -O2, 858 units): inline TLS `gottpoff
  1134 bump_state 0 other_gottpoff 0`; call form `gottpoff 0 bump_state 1239 other_gottpoff 0`;
  `data.o` 0 and 0; `stubs.bin` not an object (`llvm-readelf` rc 1); root-stack calls 0 against 14.
  `TlsJitLink/linkerFlavourRefused` passes. PASS.
- T1, T2, T3: `test --filter Tls` 29/29 (17 new, 12 `eco-system/SocketTls*`). PASS.
- Step 5: `TLS fast paths: on` (default and `ECO_JIT_LINKER=jitlink`), `off (ECO_JIT_TLS=0)`,
  `off (linker is RuntimeDyld)`; each run printed the three `range` lines, rc 0. PASS.
- M8 under JITLink with inline TLS (each once, `/tmp/ecorun/12/legs.log`): elm 1935/1935 (also
  `ECO_GC_WALK_CHECK=1`, `ECO_JIT_EAGER=1`, `ECO_JIT_UNIT_MAX_OPS=0`, `ECO_JIT_UNIT_MAX_OPS=0
  ECO_GC_WALK_CHECK=1`, `ECO_JIT_TLS=0`, `ECO_JIT_LINKER=rtdyld`); stress 115/115 (default, tiny
  nursery, tiny nursery with walk check, rtdyld, rtdyld tiny nursery); codegen 527/527 (also
  eager); eco- 670/670; port 38/38; Jit 63/63 (also rtdyld); Unit 46/46; StackMap 50/50;
  StackUnwind 14/14; StackWalkCheck 6/6; EcoRunLaunch 18/18; late failure 125 lazy and eager;
  `run-eco-run-tests` 68/68; `run-eco-run-front-tests` 11/11; `run-eco-run-controls` 9/9;
  `TEST_FILTER=eco-divergence/ run-jit-run-e2e-quick` 6/6; TSan scheduler driver `ok`, 0 warnings;
  `check-jit-symbols`, `check-private-unwind`, TLA canary, kernel licence check rc 0. No `stack
  walk check` line. PASS. `run-jit-run-e2e` (Gate B2): not run, the user's go.
- 08's A2 on the compiler-sized run: not evaluated (no bootstrap).
- Static musl (step 7): the Docker block is written (`docker/static-build.Dockerfile`, last in
  `eco-builder`); owed to the user's Docker build. Musl stays on calls.
- Invariant rows: `;JitHostTls;` 1 row, 6 fields; CGEN_103 and HEAP_034 6 fields each; the
  `EcoBackend.cpp` grep prints 0. PASS.

### 12 review fixes (2026-12-17, carried out by sub-plan 13)

An independent review (`/tmp/ecorun/12-review/REVIEW.md`, T1-T7) was taken into sub-plan 13 by
the master as a separate final round. Each finding was checked against the code first and held as
described. Evidence: `/tmp/ecorun/13/rv-before.txt` (the new tests on the code before the T2
wiring: `TlsJitLink/withoutOffsetsRefused` failed, and `TlsJitLink/runtimeDyldRefusesInlineTlsObject`
ended the test process with SIGSEGV: RuntimeDyld linked the GOTTPOFF object and it ran wrong),
`/tmp/ecorun/13/rv-after-tls.txt` (`Tls` 46/46).

1. **T2 (fixed):** an engine without `hostTls` (RuntimeDyld, macOS and Windows defaults,
   `ECO_JIT_TLS=0`, any direct `EcoJIT::create` caller) runs `refuseInlineTlsRelocations` as its
   object transform after the caller's: any relocation against the two names or a thread-local
   symbol, any thread-local symbol or section is an error naming it, before the linker sees the
   object. Tests `TlsJitLink/runtimeDyldRefusesInlineTlsObject`, `TlsRelocRewrite/refuseOnly`, and
   13's E2E case `cache-wrong-tls-mode-entry` (an inline-TLS object at the key of a RuntimeDyld
   run's unit is refused at the link, deleted from the cache and lowered afresh).
   `TlsJitLink/withoutOffsetsRefused` now expects the engine's own refusal (it names
   `R_X86_64_GOTTPOFF` and `eco_tl_bump_state`) instead of JITLink's graph-builder text: a test
   expectation changed because the behaviour changed (the refusal comes earlier).
2. **T1 (fixed):** the rewrite also accepts `addq foo@GOTTPOFF(%rip), %reg` (REX.W 03 /r), which LLVM
   emits when the word's address is itself a value. `TlsRelocRewrite/otherInstructionRefused` now
   patches the opcode to 0x2B (it patched 0x03, the add form, which is now accepted: a changed
   expectation); new `TlsRelocRewrite/addFormAccepted` and `TlsJitLink/addFormRuns` (the review's
   `@h`, which returns the fresh thread's `&eco_tl_bump_state`).
3. **T3 (fixed):** `LazyEngine::stackMapsComplete()` (02's installStackMap hook, on the program
   thread before any JIT code runs) re-checks the offsets with `checkHostTlsOffsets`; a mismatch
   prints `<prefix>inline TLS: ... on the program thread (CGEN_104)` and exits 125. The form now
   needs glibc or a checked static musl build (`ECO_JIT_TLS_STATIC_MUSL`, set by CMake with
   `ECO_STATIC_MUSL` and `ECO_JIT_TLS_MUSL`): any other libc keeps the call form. Test
   `TlsOffsets/wrongOffsetsFail` (wrong offsets fail on a second thread).
4. **T4 (fixed):** `decideHostTls` reads `ECO_JIT_TLS` once per process; exactly `0` still turns the
   form off (documented in `docs/options.md`).
5. **T5 (fixed):** the patched section must be executable (`SHF_EXECINSTR`); prefix bytes before REX
   are not checked (comment: harmless under the retyping). Test `TlsRelocRewrite/nonTextSectionRefused`.
6. **T6 (tests):** `TlsRelocRewrite/{code4Refused, tlsdescRefused, generalAndLocalDynamicRefused,
   relSectionRefused, threadLocalSectionRefused, undefinedOtherTlsSymbolRefused,
   shortOffsetRefused}`, `TlsJitLink/{dataObjectsApplyTransform, registerSymbolsRefusesNames,
   highRegisterRuns}` (an inline-assembly `movq eco_tl_bump_state@GOTTPOFF(%rip), %r9` executed under
   JITLink on a fresh thread), `TlsOffsets/agreement` (loadProgram's check is now
   `checkInlineTlsAgreement`).
7. **T7 (recorded):** comment at the initialiser loop in `linkAndPublish`: with inline TLS an
   initialiser that touched the heap would use the compile thread's null TLS words; the rule that
   initialisers do not touch the Elm heap covers it.

### Requirements on later plans

- **13:** key `ObjectLoweringOptions::jitInlineTls` (one more field of the key; it changes every
  unit object; `ECO_JIT_TLS` and the build option `ECO_JIT_TLS_MUSL` reach the objects only
  through it). Cache the object as lowered (before `linkObject`): the rewrite runs inside
  `linkObject` on every link, and the offsets are bound at link time through the absolute
  symbols, so the offset values are not part of any object and need no key. Link cached objects
  only through `linkObject`/`linkDataObjects`, never `lljit().addObjectFile`.
- **15:** `docs/eco-run.md` lists `ECO_JIT_TLS`; keep step 7's Docker block last in `eco-builder`
  (it rebuilds `eco-run` twice) or copy `eco-run` out before it.
- **Any later re-lowering (14's design):** objects enter only through `linkObject`.
- **13 (from the 11 review round done by this plan's agent):** `ObjectLoweringOptions::dataSliceGlobals`
  can now come from `LoadOptions::dataSliceGlobals` (C++ only); 13 keys the resolved field, as 11
  required. `linkDataObjects` returns the slices in input order and leaves out a slice that defines
  nothing.

## Tests

All in the `test` binary, registered in `test/main.cpp`. **No test writes a runtime TLS word on
a thread that has a heap** (R10-9):

- writes happen only on fresh `std::thread`s or `pthread`s, which never call `initThread`;
- each such write is saved first and restored before the thread ends, by an RAII guard
  `TlsWordGuard` (in the test file: it saves `eco_tl_bump_state` and `Elm::eco_tl_root_sp` in
  its constructor and writes them back in its destructor);
- the main thread is only read.

| id | file (new) | asserts | command |
|---|---|---|---|
| T1 `TlsOffsets` | `test/codegen/TlsOffsetsTest.cpp` | Linux x86-64 glibc (`__x86_64__ && __GLIBC__`): `hostTlsOffsets()` has a value, equal to `&word - %fs:0` on the main thread (read only). On a `std::thread` and on a `pthread` with a 64 MiB stack: `checkHostTlsOffsets` succeeds; under `TlsWordGuard`, a value written to each word reads back through `%fs:offset` (inline `asm`). Elsewhere: if `hostTlsOffsets()` is empty, `checkHostTlsOffsets({})` fails. `decideHostTlsWith({.linker = RuntimeDyld}, nullptr, &r)` is empty with `r` non-empty (`linker is RuntimeDyld`, or 11's step-7 error text). `decideHostTlsWith({.linker = JITLink}, "0", &r)` is empty with `r == "ECO_JIT_TLS=0"`; with `"1"` and with null it equals `hostTlsOffsets()` on Linux x86-64 glibc | `$B/test/test --filter TlsOffsets 2>&1 \| tee /tmp/eco-jit-10/t1.txt` |
| T2 `TlsRelocRewrite` | `test/codegen/TlsRelocRewriteTest.cpp` | Objects built in-process from small IR modules with `eco::createEcoTargetMachine(m, 2)` (`EcoBackend.h:96`) and emitted into a buffer by the test itself (`TargetMachine::addPassesToEmitFile` with `CodeGenFileType::ObjectFile` on a `raw_svector_ostream`). (i) One initial-exec load of each name: after the rewrite, no `GOTTPOFF`; every former one is `GOTPCREL` with the same symbol and addend; all other bytes are equal. (i-b) A copy of (i) whose REX byte before each load is patched from `0x48` to `0x4C` (destination r8-r15) is accepted the same way. (ii) An object with no TLS: the same buffer pointer comes back. (iii) A non-ELF buffer (`"not an object"`): the same pointer comes back. Negative cases, each an error naming the type or symbol: (iv) `@x = external thread_local(localexec) global ptr` gives `TPOFF32`; (v) `GOTTPOFF` against `other_tls`; (vi) a non-TLS `@eco_tl_root_sp = external global ptr` load (`R_X86_64_REX_GOTPCRELX`); (vii) an object that defines `@eco_tl_bump_state = thread_local(initialexec) global ptr null`; (viii) a copy of (i) whose opcode byte is patched to `0x03` (`add`); (ix) a copy of (i) whose first TLS `r_addend` is patched to 0 | `$B/test/test --filter TlsRelocRewrite 2>&1 \| tee /tmp/eco-jit-10/t2.txt` |
| T3 `TlsJitLink` | `test/codegen/TlsJitLinkTest.cpp` | Linux x86-64 glibc only. An `EcoJIT` with `linker = JITLink` and `hostTls = hostTlsOffsets()` links an object (built as in T2) defining `ptr @get_bump()` (loads `eco_tl_bump_state`) and `void @set_root(ptr)` (stores `eco_tl_root_sp`): `registerSymbols` with a map-building function that returns an empty map, then `linkObject(object, {"get_bump", "set_root"})` under the test's own lock (05: callers serialise links), then the two addresses from the returned `JitObject`'s `symbols`. Main thread: `get_bump()` equals the C++ word (read only). Fresh `std::thread` under `TlsWordGuard`: C++ writes `eco_tl_bump_state = &x` and `get_bump()` returns `&x`; `set_root(&y)` makes `Elm::eco_tl_root_sp == &y`. Negative: the same object on a JITLink engine without `hostTls` fails in `linkObject` with JITLink's `Unsupported x86-64 relocation type R_X86_64_GOTTPOFF`, and `lookupAll({"get_bump"})` on that engine then fails too (05 removes the object's `ResourceTracker` on a failed link); `create` with `hostTls` and `linker = RuntimeDyld` fails (Design's text, or 11's step-7 error text). `linkerFlavourRefused`: step 4 item 4 | `$B/test/test --filter TlsJitLink 2>&1 \| tee /tmp/eco-jit-10/t3.txt` |
| T4 | `run-jit-run-e2e` (10) under JITLink | every AOT E2E program gives the same output through `eco-run` with inline TLS | step 6, on the user's go |
| T5 | `ECO_JIT_TLS=0 test --filter elm-core/` | the call form still works | step 6 |
| T6 | `stress-test`, plain and tiny-nursery, under JITLink | GC under inline TLS | step 6 |

Existing suites that stay green: `run-aot-e2e` (AOT objects are unchanged: step 1's `cmp`),
`RuntimeSymbolMap`, `JitObjects`, `JitStub`, `JitLazy` (05), `JitObjectEvents`, `JitLink` (11), and `full` with
`run-jit-run-e2e-quick` on the user's go only. 13 adds its own `ECO_JIT_TLS=0` key row after this
plan.

## Acceptance criteria

- [ ] Step 0 recorded: 11's verdict, 01's run ids, R-12's verdict (or `not evaluated`), both
      caveats. On NO-GO or `not evaluated`, the front matter and the index say so (step 0 items
      5-6) and nothing below applies.
- [ ] Step 1: `s1-cmp.txt` empty.
- [ ] Step 4: with inline TLS the units have `GOTTPOFF` relocations and no `eco_bump_state`
      reference, without it the reverse; the data unit has neither; `stubs.bin` is not an ELF
      object; `TlsJitLink/linkerFlavourRefused` passes.
- [ ] T1, T2 and T3 pass on Linux x86-64 glibc.
- [ ] Step 5's three `--verbose` results, with the program's three lines where it ran.
- [ ] M8's list under JITLink with inline TLS: `build/test/test` (whole), `build/test/stress-test`,
      the tiny-nursery `stress-test`, `run-eco-run-tests`, with 11's totals; the `ECO_JIT_TLS=0`
      run; no `stack walk check` line. `run-jit-run-e2e` with 11's totals on the user's go, or
      recorded as owed.
- [ ] 08's A2 on the compiler-sized run (step 6), or `not evaluated` and the plan `partial`.
- [ ] Static musl: step 7 printed by the user, or recorded as owed (musl stays on calls).
- [ ] `;JitHostTls;` row with six fields; CGEN_103 and HEAP_034 edits made, each still six fields.
- [ ] Front matter and index updated (step 9).
- [ ] `/work/commit.txt` written with no attribution trailer.

## Invariants and documentation

Constraining rows: HEAP_034, HEAP_041, HEAP_053, HEAP_007, HEAP_020, CGEN_072, CGEN_074, CGEN_102
(`JitSymbolResolution`), CGEN_103 (`ObjectFlavour`), CGEN_105 (`JitLinkLayer`), HEAP_101
(`JitFrameWalk`), CGEN_106 (`JitLazyUnits`, 05: unit plan, renaming, stub object, data unit,
AOT unchanged), HEAP_102 (`JitLazyResolve`, 05: the resolver protocol, M33d-f), SYS_003, SYS_004.

**Add** (M1 id; if taken, the next free number; acceptance greps the name). One line, exactly six
fields, no `;` inside a field:

```
CGEN_104;MLIR_Codegen;JitHostTls;enforced;JIT CODE READS THE HOST'S TLS WORDS ONLY THROUGH STATIC-TLS OFFSETS (added via plans/eco-run-jit-12-tls-fast-paths.md). An EcoJIT engine runs objects lowered with EcoBackendJob::inlineTls only when its linker is JITLink and eco::jit::decideHostTls gave offsets: Linux x86-64 ELF, not static musl unless built with ECO_JIT_TLS_MUSL, never RuntimeDyld, never with ECO_JIT_TLS=0. The offsets are the static linker's own GOTTPOFF values of eco_tl_bump_state and eco_tl_root_sp, checked on the deciding thread against thread pointer plus offset. On such an engine EcoJIT::linkObject first rewrites (through EcoJITOptions::objectTransform) each R_X86_64_GOTTPOFF against those two names, only in the form movq disp(%rip) with addend -4, into R_X86_64_GOTPCREL, and refuses every other relocation against them, every other thread-local relocation or symbol, and any definition of them. registerSymbols defines both names as absolute symbols whose values are the offsets. The words stay written only by Allocator::setThreadHeap and the inline root-stack code, and only the mutator runs compiled code. The rewrite runs on every object the lazy engine links (each unit on the compile thread that links it at its first call and the data unit up front) and the data unit carries no TLS reference. The stub block is bytes written by the engine with no relocation and never passes through linkObject. One deterministic function decides once per run in eco::jit::loadProgram for lowering (ObjectLoweringOptions::jitInlineTls which lowerUnitModule copies into EcoBackendJob::inlineTls) and linking (EcoJITOptions::hostTls) and loadProgram refuses a run where the two disagree. The per-unit object cache key holds the value through UnitRequest;runtime/src/jit/EcoJitTls.cpp, runtime/src/jit/EcoJIT.cpp, runtime/src/jit/EcoProgramLoader.cpp, runtime/src/codegen/EcoUnitLowering.cpp, runtime/src/codegen/EcoTlsSymbols.h, HEAP_034, CGEN_103, CGEN_106
```

**Edit CGEN_103** (05's row, as 05's plan gives its text), exactly one phrase. Replace

`inlineTls false (the TLS bump state and root-stack cursor are reached by calls because RuntimeDyld mis-links initial-exec TLS)`

with

`inlineTls false (the TLS bump state and root-stack cursor are reached by calls because RuntimeDyld mis-links initial-exec TLS) unless CGEN_104 (JitHostTls) sets ObjectLoweringOptions::jitInlineTls`.

If the landed row no longer holds the first phrase verbatim, append the clause `unless CGEN_104
(JitHostTls) sets ObjectLoweringOptions::jitInlineTls` right after the row's description of the
JIT's `inlineTls` value instead; the row keeps six fields.

**Edit HEAP_034**: after "exported via eco_bump_state() (declared memory(none)+gc-leaf+speculatable
so LLVM may CSE/hoist the thread-stable address)" insert ", and read by AOT code, and by JIT code
under CGEN_104 (JitHostTls), from the initial-exec TLS word eco_tl_bump_state, which
Allocator::setThreadHeap alone keeps equal to it".

Documents: the `EcoBackend.cpp` comments (step 8); `docs/eco-run.md` is 15's.

## Risks and fallbacks

| risk | how it shows | response |
|---|---|---|
| R-12 flat, as the AOT history suggests | NO-GO at step 0 | the plan is abandoned at no cost |
| 11 NO-GO | step 0 item 1 | NO-GO without measuring |
| a future LLVM emits another TLS form for these loads (for example APX `CODE_4_GOTTPOFF`) | `linkObject` refuses the object (the rewrite, as its transform), naming the type, when the first unit with that form links: before `main` for the init and main units, otherwise mid-run, where `eco-run` prints a line naming the function and ends with status 125 (M33g); T2(i) fails at build time | extend the accepted form only if its meaning is still "GOT slot holds the TP offset"; otherwise set `ECO_JIT_TLS=0` until fixed |
| musl differs | step 7 fails | musl stays on calls (already the default) |
| a JIT host whose runtime is a `dlopen`ed library | offsets not link-time constants | not a supported host (index 3.1); `checkHostTlsOffsets` fails, so the form is off |
| a relaxation by the JIT linker | — | none expected: JITLink never relaxes `GOTPCREL`, and any relaxation of a GOT load still yields the symbol's value, which is the offset (R10-6) |
| 05's dump tool does not write `data.o` or `stubs.bin` | step 4 counts no `data` line, or `llvm-readelf` finds no file | recorded; their lack of TLS references rests on how they are made (Design), and the rewrite still runs on the data unit as it links |
| the rewrite adds time to every unit's first call | lazy pause per first call grows; under 06 too, since linking (and so the rewrite) waits for the first call | it is one pass over the relocation sections and a copy only when something is rewritten, inside the serialised link (05 Design 9); 01's lazy pause totals (`eco-run: ` rows) show it if it matters. If it does, the rewrite can move to the end of `lowerUnitModule` (outside the link lock and, under 06, off the pause), as a step of this plan |

## Contract changes

1. **Index 3.5** (reported to the master; the index is not edited by this plan except in steps
   0 and 9): the "host TLS (GO only)" row lists `eco::jit::HostTlsOffsets`, `hostTlsOffsets()`,
   `checkHostTlsOffsets`, `rewriteInlineTlsRelocations`, `decideHostTls`, `decideHostTlsWith`,
   `EcoJITOptions::hostTls`, `eco::ObjectLoweringOptions::jitInlineTls`,
   `eco-native-lower-check --jit-inline-tls`; the variables table gains the CMake option
   `ECO_JIT_TLS_MUSL` (owner 12).
2. **Index Part 4, row 12:** depends on 05 (the lazy engine), 11 (GO) and 08 (A2 in step 6).
3. **For 05 (already landed when this plan runs; M29, so nothing is required of it).** This plan
   now uses 05's final names: `ObjectLoweringOptions` (gains `jitInlineTls`), `UnitRequest`,
   `lowerUnitModule` (sets `job.inlineTls` from it), `loadProgram` (the engine set-up),
   `EcoJIT::linkObject` with 11's `objectTransform` (the object path), `eco-native-lower-check
   --out=<dir>` (the dump tool; 05 already names `--jit-inline-tls` for this plan). It assumes
   only what 05 states: every object the engine links goes through `linkObject` (the data unit,
   every unit, a cached unit), and the stub block is bytes that never do (05 Design 7, Contract
   changes item 1). The pre-lazy assumptions (`addObject`, `linkerBindsTls()`,
   `JitObjects/refusesTlsObject`, a per-unit request field, dump flavour flags) are withdrawn.
   05 has no TLS refusal; this plan replaces it with `loadProgram`'s agreement check (Design).

## Open questions for the master

1. **Julia's linker-neutral TLS method, as an option (not a change of scope).** Julia reaches its
   per-thread GC stack word without any TLS relocation in JIT code:
   - `emit_pgcstack_tp` (`/work/julia/src/llvm-ptls.cpp:74-119`) emits the thread pointer as inline
     assembly (`movq %fs:0` on x86-64, `mrs tpidr_el0` on AArch64 Linux, `mrs tpidrro_el0` with
     the pthread-key slot on Apple AArch64) and adds an offset;
   - `fix_pgcstack_use` (`:139-267`; the branch is `:211-247`) loads that offset from a data slot (`jl_image_tls_offset`,
     created at `:293`; for JIT code bound to the runtime's `jl_tls_offset`,
     `/work/julia/src/codegen.cpp:11576`) as an invariant load, and branches: offset not `-1` →
     `tp + offset` (fast, weight 9), else a call to the getter from another slot (slow);
   - the runtime sets the offset once, after a probe: `jl_check_tls`
     (`/work/julia/src/threading.c:782-821`) finds the thread pointer and the executable's
     `PT_TLS` size with `dl_iterate_phdr`, checks the word lies in the static block
     (`jl_check_tls_bound`, `:731-752`), writes a marker into the word, reads it back through the
     inline load, restores it (`:811-819`), and only then publishes `jl_tls_offset`; on macOS
     (`:248-266`) it probes the pthread-key slot the same way. Julia's object cache hashes the
     offset value into its key (`/work/julia/src/objcache.cpp:382-384`).

   What it would change for eco, if the master chose it (a later plan or a rewrite of this one):
   - **No dependency on 11's GO.** No `GOTTPOFF` or other TLS relocation reaches the linker, only
     a reference to a data symbol (the offset slot), which RuntimeDyld and JITLink both bind; the
     rewriter (`rewriteInlineTlsRelocations`), `linkerBindsTls()` and the absolute symbols would
     not be needed. Condition 1 of the chain would fall away; R-12 would still decide.
   - **A per-thread probe instead of a link-time constant.** Unset (`-1`) means the call form, so
     the probe may run late and on the mutator itself (after 02's `initThread`, any time before
     or after `__eco_init_globals`): code that runs before the probe takes the slow path, which
     removes the M15 timing question (R10-2) instead of arguing it away; compile threads and
     other threads would need no probe because they run no Elm code (M33d).
   - **A backend change:** a third TLS form in `emitBumpStateAddr` and `expandRootRangeOps` for
     the `Jit` flavour (inline-assembly thread pointer, invariant load of the offset, compare and
     branch to the existing call), with its own tests and invariant text; AOT objects unchanged
     (M33j). Per access it costs a hoistable load, a compare and a predictable branch, against
     this plan's hoisted GOT load.
   - **More platforms within reach:** static musl after the probe passes there (no
     `ECO_JIT_TLS_MUSL` build switch), and possibly Linux on other architectures; not macOS
     arm64 as eco's words are TLV variables, not pthread keys (a runtime change would be needed).
   - **Cache key:** the objects would name the slot, not hold the offset, so 13 would key only the
     flavour flag, not the offset value (unlike Julia, which hashes the value).

   Recommendation: keep this plan as designed (smallest change, both conditions measured first);
   consider the Julia form only if R-12 is GO and 11 is NO-GO, since then it is the only route to
   inline TLS. Meanwhile this plan assumes the rewrite design.

The first draft's other questions stay settled: identity with `eco make` objects was never a
reason for the work (13 never shares objects with `eco make`), and is now moot under the lazy
engine; dev mode is measured by neither arm, per M13.

## Errors found in the index's Part 1

- Q1, "ORC cannot resolve initial-exec TLS" (now corrected in the index). More exactly: JITLink
  rejects `R_X86_64_GOTTPOFF` at graph build, and RuntimeDyld accepts it and binds it wrongly.
- Q5, "JIT'd TLS needs the ORC runtime": true for TLS *defined in* JIT code, not for the host's
  TLS (now corrected in the index).
