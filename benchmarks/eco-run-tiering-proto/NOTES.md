# eco-run tiering prototype (step 01): notes

Plan: `plans/eco-run-tiering-01-prototype.md`. Index: `plans/eco-run-tiering.md`. The prototype is a
throw-away patch on eco-run. It is **not in the tree**: `step.patch` in this folder holds it, the
tree was restored after the binary was built, and every measurement used the kept binary.

| thing | where |
|---|---|
| the patch (15 files; `runtime/src/jit`, `runtime/src/codegen`, `test/jit`) | `step.patch`, apply with `cd /work && patch -p1 < benchmarks/eco-run-tiering-proto/step.patch` |
| the prototype binary and its sha256 | `/tmp/ecorun/tier-build/keep/tier01/eco-run-proto` (`a8672092ee228915…`), `eco-run-proto.sha256`, a copy of `step.patch` |
| the row runner, decision rules and summary | `proto-run.py` |
| every row and the decision tables | `results.md` |
| raw output | `/tmp/ecorun/tier-build/step01/` (`rows.csv`, `json.csv`, `bench.csv`, `rows/`, `raw/`, `json/`, `bench/`, `legs/`, `session.log`) |

The plan names `/home/dev/ecorun-keep/tier0{0,1}/` and `/tmp/ecorun/tier/01/`. The series' brief
moved them to `/tmp/ecorun/tier-build/keep/tier0{0,1}/` and `/tmp/ecorun/tier-build/step01/`.
`/tmp` does not survive a reboot: the binary can be rebuilt from `step.patch` on the tree of
2026-12-18 (stock `eco-run` sha256 `2f82eb2c6908…`).

Every change in the patch carries the marker `PROTO (tiering 01)`.

## What each part of the patch does

**Placement (`CodeSlab.{h,cpp}`, `EcoJIT.{h,cpp}`).** `enum class LinkPlacement { Packed,
FreshPages }`. `CodeSlab::prepareLink(bytes, placement)` rounds the slab's low cursor up to a page
for `FreshPages`, so the pages the link makes writable hold no published code. `linkObject(object,
anchors, placement)` passes it through; both linkers (JITLink and RTDyld) take it. `Packed` is
today's behaviour and the default.

**The tier-1 lowering (`EcoBackend.{h,cpp}`, `EcoUnitLowering.{h,cpp}`,
`EcoUnitLoweringKey.cpp`).**
- `LazyUnitNames::bodyPrefix` (default `__eco_body.`): a tier-1 lowering names its bodies
  `__eco_hot.<member>`. The lowering key counts five fields of `LazyUnitNames`.
- The ABI check (D6 (a)): `protoMemberAbi(function)` is a string of the function's type, calling
  convention, GC name and ABI-relevant attributes. `lowerUnitModule` records it for every member
  after translation (`abiBefore`); `renameLazyUnitBodies` compares it after the pipeline and fails
  the lowering with `lazy unit: ABI of '<name>' changed`.
- `protoSetTierLowering(bool)` (thread-local) selects the prefix; `protoSetAbiFault(name)` makes
  the check fail for one member (test only).
- `GcLeafLedger::protoCheckRelower`: a tier-1 lowering must not lose a GC-leaf stamp the tier-0
  lowering of the same unit committed. Only leaf declarations are committed for tier 1.

**The scheduler (`EcoUnitScheduler.{h,cpp}`).** `struct ProtoTier` holds the mode, the thread rule,
k, the placement, the pack wait and callbacks. `requestTierUp(unit)` queues a unit.
- Thread rules (D3): `idle` = (a), tier jobs only on threads S+1..T-1, at most k; `quiet` = (b'),
  speculative threads also take tier jobs when the speculation queue is empty; `ahead` = (b),
  speculative threads take tier jobs before speculation.
- Links: thread 0 links tier objects (`fresh`, rule R-A) between demand work; `fresh-self` lets
  the tier thread link its own object (control); `pause:<ms>` links up to 8 waiting objects
  `Packed` inside each demand pause, and `FreshPages` on thread 0 once an object has waited
  `<ms>`; `sync-fresh` / `sync-packed` tier a unit inside its demand pause, before the unit is
  published (P7, with `ECO_RUN_SPECULATE=off`).
- `finishForExit` drops the queue (or drains it for at most 120 s with `ECO_PROTO_TIER_DRAIN=1`).
  A fatal error on a tier thread is absorbed as on a speculative thread.

**The engine (`EcoLazyEngine.{h,cpp}`).** `protoLowerHot(unit, cancel)` lowers a unit at
`kTierUpLevel` = 2 with the tier split facts; `publishHot(unit, lowered, placement, slabBytes)`
links it, issues `membarrier(PRIVATE_EXPEDITED_SYNC_CORE)` after the link and stores the slots.
`protoConfigure` reads the variables below. A monitor thread queues the hot list's units at their
`hot_s` times (all signals blocked, re-check every 10 ms). The tier split facts are built once, on
the first tier job (`splitFactsParamsForLevel(2)`; `ECO_PROTO_TIER_FACTS=base` uses the engine's
tier-0 facts instead, D13 (b)). The sampler is a CPU-time timer on the mutator
(`SIGRTMIN + 4`, `SIGEV_THREAD_ID`) whose handler writes the interrupted PC into a 4096-entry
ring; nothing reads the ring.

**Tests (`test/jit/JitLinkTest.cpp`, `test/jit/JitLazyTest.cpp`).** `JitLink/ProtoFreshPagesPlacement`,
`JitLazy/ProtoHotBodyPrefix`, `JitLazy/ProtoAbiCheck`, `JitLazy/ProtoRedirectWhileRunning`.

## The variables

| variable | values | meaning |
|---|---|---|
| `ECO_PROTO_TIER` | `off` (default), `list`, `all` | `list`: tier the units of the hot list at their times. `all`: queue every eligible unit when it is published |
| `ECO_PROTO_TIER_LIST` | path | step 00's `hotlist-<mode>-<a|b>.csv` (`head,unit,ops,hot_s,…`); units are matched by head name |
| `ECO_PROTO_TIER_THREADS` | `idle`, `quiet`, `ahead` | D3 (a), (b'), (b) |
| `ECO_PROTO_TIER_K` | integer | at most k tier jobs at once |
| `ECO_PROTO_TIER_PLACE` | `fresh`, `fresh-self`, `pause:<ms>`, `sync-fresh`, `sync-packed` | see "Links" above |
| `ECO_PROTO_TIER_FACTS` | `tier` (default), `base` | D13 (a) or (b) |
| `ECO_PROTO_TIER_MAX_OPS` | integer, default 2048 | larger units are not eligible |
| `ECO_PROTO_TIER_DRAIN` | `1` | finish the queue at exit (correctness rows) |
| `ECO_PROTO_TIER_LOG` | path | the proto log, written at exit |
| `ECO_PROTO_SAMPLER` | microseconds of mutator CPU time | arms the sampler (P8) |

A bad value, a failing `membarrier` registration or a failing timer exits with status 3.

The proto log is CSV: a header line `# eco-run proto v1 mode= threads= k= place= facts= max_ops=
T= S=`; one row per queued unit (`unit, head, ops, hot_s, queued_s, start_s, lowered_s, linked_s,
published_s, thread, placement, object_bytes, slab_bytes, outcome`); and an end line with the
counters (`queued lowered published abandoned abandoned_abi cancelled packed fresh tier_cpu_s
link_cpu_s facts_ms exit_wait_ms drain_ms list_missing list_ineligible eligible slab_bytes
startup_tiered fatal pauses_behind_link behind_link_ms samples overruns wraps`).

## Shortcuts

- A **hot list instead of detection**. Every `list` row is optimistic: perfect foresight, no
  detection lag, no sampler, no wrong guesses.
- The tier facts are built on the first tier job, and the build fans out over the MLIR pool (the
  plan said serial on the tier thread).
- No publication hook: perf map, jitdump and debugger registration do not see tier-1 objects.
- No unit-log rows for tier objects; the proto log replaces them.
- `SIGRTMIN + 4` is taken without the reservation API.
- `membarrier` failure exits 3; there is no fallback.
- Tier-0 code is never freed. Tier-1 objects are not cached.
- The sync arms tier the start-up units (lowered before `main`) on the compile threads while the
  mutator waits parked in `markMainStarted`; they do not link on the mutator's stack.

## What it does not do

Detection (step 05), the tier policy and its constants (theta, back-off, 09), caching of tier-1
objects (07), reclaiming tier-0 code, Windows and macOS (no `membarrier`), TSan coverage of the
redirect (03's `jit-tier-tsan`), the product tests and invariant rows (02, 03, 06).

## Differences from the plan (details in the step report)

- `ProtoRedirectWhileRunning` is in `JitLazyTest.cpp` (it needs the lazy engine), calls the member
  3 x 10^8 times with the tier-1 object lowered beforehand (10^6 calls end before any link), and
  enters its loop through a non-certain block so that the callee is in another unit.
- The placement and linker parts were written before the red build, so the red build shows only
  the three missing engine entry points.
- `--filter Proto` also matches one `elm-bytes` test whose name contains "Protocol".
- The `P8legs` (script tests with the sampler armed) ran on the prototype build before the tree
  was restored, so the patch was applied once, not twice.
- `run-jit-run-e2e-quick` cannot run as a target in this tree state, with or without the
  prototype (its JIT-suite MLIR needs `build/test/test`, which `full` runs, and two `sh -c`
  commands of the target fail with `not found`); the runner was called directly on the quick list.
- The plan's file:line references and sha256 values of "Current state" were stale against the tree
  (as step 00 found); the patch follows the code.
- The peak rows' time limit is 2400 s (step 00: 900 s), because the P7 rows lower without
  speculation.
