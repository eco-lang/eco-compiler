# Lowering memory loop: experiment protocol

This loop lowers the peak memory of the backend lowering, one change at a time, without making it
slower. The backend lowering is `eco-boot-native <compiler>.mlir -o <exe>`: the MLIR pipeline,
the EcoSplit partition clone, then per partition translation, RS4GC, opt and object emission, then
the link. The motivating target: on 2026-12-11 the default lowering was OOM-killed at about 9 s in an
8 GiB cgroup, and only `--split-codegen=1` fitted (6.2 GiB, but 9:20 wall).

The candidates are the eight proposals from the 2026-12-11 investigation (§7). They are tried in
their ranked order.

**Peak RSS is the primary measure; wall time is the guard.** Each step is ONE lowering run
against the recorded reference. There are no A/B reruns.

## 1. The workload

| | |
|---|---|
| input | `build/compiler/build-kernel/bin/eco-compiler-boot.mlir`, Stage 7b's input, 15,394,770 B, SHA-256 prefix `46e62014cfe30196`. FIXED for the whole series: never regenerate it mid-series. `lowering.sh` records the hash in every row, so a change shows. |
| tool | `build/runtime/src/codegen/eco-boot-native`, rebuilt with the step's change |
| flags | none: the shipped defaults. A step that changes a default edits it in source, so the command line never changes. |
| output | the native compiler ELF, 135,896,568 B at the series base |
| machine | devbox-xeon6: 24 cores, 15 GiB RAM, 16 GiB swap file |

## 2. The loop: one iteration per step

The reference is the BEST row so far: the baseline, or the last kept step. A rejected step never
becomes the reference, and the reference is never re-measured.

1. `benchmarks/lss-loop-snap.sh verify mem-<ref>`: the live tree must match the reference snapshot.
2. Implement the step. Snapshot it: `lss-loop-snap.sh snap mem-try-<id> "<short name>"`. Save the
   patch: `lss-loop-snap.sh diff mem-<ref> mem-try-<id> > stats-lowering-mem/<id>.patch`.
3. Build: `cmake --build build --target eco-boot-native`. Nothing else may build during step 4.
4. Measure with ONE run (§3).
5. Verdict (§4). Write the entry (§8), whatever the verdict.
   - **Keep:** `lss-loop-snap.sh snap mem-keep-<id> "<short name>"`. It becomes the reference.
     Then run the 8 GiB fit check (§3) and record FITS or OOM in the entry.
   - **Reject:** `lss-loop-snap.sh restore mem-<ref>`, then `verify mem-<ref>`. Run
     `cmake --preset build` if the step added or removed files, then rebuild `eco-boot-native`.

**Cheap sanity checks run on every step:**
- `rc == 0`, and the ELF exists. A crashed run is fast and small and would read as a win.
- `cmp` of the ELF with the base ELF. A step whose ELF differs is marked `codegen-changing`.
  Such a step needs the correctness gates in §5 before the series closes.

**Correctness gates are batched, not run per step.** They run once, at the end of the series, and
only on the user's go (§5).

## 3. Commands (run from `/work`)

```bash
ulimit -c 0
L=stats-lowering-mem                         # logs, kept for the series (git-ignored)
ID=<step id>                                 # base, M1, M2, ...
# wait for an idle machine; lowering.sh refuses to run above load 1.0
local-dev/bench-history/bin/lowering.sh --keep-out $L/$ID.elf mem-$ID
cmp $L/base.elf $L/$ID.elf && echo IDENTICAL
rm -f $L/$ID.elf                             # once compared (keep base.elf)
```

`lowering.sh` writes the run into the lowering history (`local-dev/bench-history/lowering/`):
wall, user, sys and max RSS in `runs.csv`, the phase and pass times in `<run-id>.csv`, and the
printed tables and `/usr/bin/time -v` report in `raw/<run-id>.txt`. Compare two runs with
`local-dev/bench-history/bin/lowering-compare.py`.

**The 8 GiB fit check** is for kept steps only. It is untimed and runs after the measured run,
never alongside it:

```bash
benchmarks/lowering-mem-fit.sh $ID           # prints FITS or OOM, and the cgroup's memory.peak
```

**An RSS timeline** is a diagnostic leg, untimed, used when a verdict needs explaining. It
samples `/proc/<pid>/status` every 0.1 s, with `ECO_LOWERING_TIMELINE=1` for the phase times.

Nothing else may run on the machine during a measured run: no `perf`, build, test or agent.

## 4. The keep rule

Let the reference's numbers be RSS_ref (max RSS) and wall_ref.

- **KEEP** when both hold:
  - max RSS falls below RSS_ref by more than **64 MiB** (256 MiB before amendment 1, below);
  - wall is at most **wall_ref + max(1.0 s, 2 % of wall_ref)**.
- **REJECT** otherwise. This covers an RSS gain inside the noise floor, a wall rise beyond the
  tolerance, and a crash or a failed sanity check.
- A wall gain with flat RSS is REJECTED by this loop. Its entry says so, so the change can be
  taken up as a separate speed step.

**The noise floors come from two runs of the series-base tree before the loop existed:**

| run | wall | max RSS |
|---|---|---|
| `20261211-080716-pr42-on-linear`, via `lowering.sh` | 55.03 s | 11,244,912 kB (10.72 GiB) |
| investigator D's default leg | 55.6 s | 10.68 GiB |

The RSS floor of 256 MiB is about 6× the spread seen there, because glibc's arena placement
depends on thread scheduling. The wall tolerance is about 2× the spread.

**Amendment 1 (2026-12-11, after step M4, at the user's review): the RSS floor is 64 MiB.**
- The 256 MiB floor was a guess about glibc's arena placement. Since M1, the allocator is
  jemalloc.
- Two runs of the `mem-keep-M1` tree measured 6,146,252 kB (the M1b run) and 6,133,716 kB (its
  8 GiB fit run): a spread of 12 MiB. The new floor is about 5× that.
- Under the new floor, the steps judged before it were re-judged:
  - M4 (−86 MiB, −0.43 s, ELF identical) becomes KEEP.
  - M3 (−41 MiB) and M2 (−15 MiB) stay REJECT.

## 5. Batched correctness gates (end of series, on the user's go, `ulimit -c 0`, serial)

These run only if a kept step is `codegen-changing`, or touched the backend's threading:

1. **E2E:** wipe the caches, then run `cmake --build build --target check`. This is enough when
   only C++ changed; use `--target full` if the Elm compiler changed.
2. **Unit tests:** rebuild `test`, which links `libEcoPasses.a` itself, then run `build/test/test`.
3. **Bootstrap fixed point** for a codegen-changing step: the lowered compiler compiles the
   compiler source, and the MLIR must be identical to `eco-compiler-boot.mlir`.

## 6. Reading the numbers

At the series base, RSS climbs as follows:
- ~0.4 GiB after the parse;
- 2.2 GiB at the end of the MLIR pipeline (6 s);
- ~5 GiB after the EcoSplit clone (6.6 s);
- a plateau of 10.4–10.9 GiB from 11 s to the end.

Partition 0 is a straggler, at 45.6 s against 21–26 s for the others.

`malloc_stats` at the peak showed only ~4.5 GiB live. The rest was glibc arena memory, stranded
for two reasons:
- The partition workers are fresh `std::thread`s, so they never reuse the MLIR thread pool's
  arenas, where the pipeline and the clones were allocated and freed.
- `mallopt(M_TRIM_THRESHOLD, 1 GiB)` (`eco-boot.cpp:657`) keeps the freed memory from the OS.

Steps M1–M3 attack the stranding, and M4–M8 the live volume. Once M1 is kept, M2 and M3 are
expected to measure flat.

## 7. The steps

Each step gives its idea, the change, the expected effect from the investigation, and the risk.

### M1. A scalable allocator in the glibc build (mimalloc, then jemalloc)

- **Idea:** an allocator whose freed memory is reused across threads and handed back to the OS
  promptly. Measured with jemalloc by `LD_PRELOAD` (`background_thread:true,dirty_decay_ms:1000,
  muzzy_decay_ms:0`): peak 10.68 → 5.72 GiB, wall 55.6 → 47.8 s, user 637 → 567 s, ELF
  byte-identical.
- **Change:** link the vendored mimalloc (v2.5.2, already fetched for the static musl build,
  `CMakeLists.txt:492-517`) into `eco-boot-native` in the glibc build as a malloc override. The
  `mallopt` calls then no longer matter.
- **Risk:** sanitizer builds must not get it. Unmeasured: mimalloc's default purge delay may not
  match the tuned jemalloc numbers.

### M2. Arena reuse: run the partition workers on MLIR's thread pool

- **Idea:** the clones are made, and the source module is torn down, on MLIR pool threads. The
  workers are new threads, so glibc gives them new arenas, and the pool arenas' 4.6 GiB (0.04 GiB
  in use) is stranded.
- **Change:** either run the worker bodies on the context's thread pool, or clone each partition
  on the thread that then translates it. The second is chosen if the pool's size limits the
  worker count.
- **Expected:** −2.5 to −4 GiB under glibc malloc; flat if M1 is kept.
- **Risk:** pool tasks must not wait on pool tasks; the worker's own `parallelForEach` calls
  could deadlock or serialize.

### M3. `malloc_trim(0)` on the main thread at phase boundaries

- **Idea:** return freed arena memory to the OS. Calls are placed after the source teardown, while
  the workers drain, and before the link. Never on the workers' hot path.
- **Expected:** the crude test (3 points) measured peak 7.96 GiB, wall flat. Flat if M1 is kept,
  since `malloc_trim` acts only on glibc's heap.
- **Risk:** `malloc_trim` takes every arena's lock while it walks it, so a call while workers
  allocate can stall them.

### M4. Move owned functions into their partition instead of cloning them

- **Idea:** `buildPartitions` (`EcoSplit.cpp:417-423`) clones every function, including the ones
  a partition owns (role 1). Each owned body has exactly one home, so it can be MOVED out of the
  source module. Only imported copies (role 2) and declarations (role 3) need cloning.
- **Expected:** −1.2 to −2 GiB at the plateau, which starts as the clone finishes, plus a faster
  split step (0.56 s).
- **Risk:** the move must not race the parallel clones that read the source bodies. It must also
  keep the ELF byte-identical: the op order within a partition must stay the same.

### M5. Drop dead functions at the eco level

- **Idea:** 19,386 of 57,468 functions are unreachable after template expansion, mostly orphaned
  `List_foldr`/`foldl`/`foldrHelper`/`reverse` specializations. They make up 23 % of the ops.
  They are lowered through the whole MLIR pipeline and cloned, and only GlobalDCE drops them, in
  LLVM.
- **Change:** an MLIR pass, after the templates are expanded, deletes the functions not reachable
  from the roots. The input MLIR stays fixed, so the front end is not touched in this loop.
- **Expected:** −0.1 to −0.4 GiB alone, plus some MLIR pipeline time.
- **Risk:** the root set must be right: `main`, exports, address-taken symbols, and symbols the
  runtime references by name. May be `codegen-changing`.

### M6. Don't import `$cap` copies that the worker then drops

- **Idea:** partitions import `$cap` bodies so they can inline them. A worker drops any copy over
  64 instructions without inlining it; there are 5,038 such copies. Don't import them; give the
  partition a declaration instead.
- **Expected:** −0.3 to −1 GiB.
- **Risk:** the 64-instruction test runs on LLVM IR after translation, so the MLIR-side
  estimate may differ. Any mismatch changes the bytes. Must stay byte-identical, or be marked
  `codegen-changing`.

### M7. Memory-aware admission, and the partition-0 straggler

- **Idea:** all 24 workers translate at once, so their peaks coincide. Admitting workers by a
  memory budget lowers the peak, at a cost in wall. Partition 0 takes 45.6 s against 21–26 s
  for the others: it gets the heaviest function on a tie-break, every unplaced global and the
  non-symbol ops (`EcoSplit.cpp:222`, `:243`, `:472`). The ~20 s of slack it leaves can pay for
  the admission.
- **Change:** first find out what makes partition 0 slow (`ECO_MLIR_SPLIT_STATS`,
  `ECO_MLIR_SPLIT_OWNERS`), then rebalance. If there is slack, start the heaviest partitions first
  and cap how many translate at once.
- **Risk:** rebalancing changes the ELF bytes (deterministically), so `codegen-changing`.

### M8. A compact marker-call op

- **Idea:** `llvm.call` ops are about 30 % of the module's bytes, many of them calls to marker
  functions with fixed shapes. A smaller op for them, expanded at translation, shrinks the MLIR
  that every clone carries.
- **Expected:** about −0.4 GiB.
- **Risk:** large effort; translation must produce the same LLVM IR.

## 8. Runs

Entry format: the table row first, then at most ten lines of prose. The run ids are those of the
lowering history (`local-dev/bench-history/lowering/devbox-xeon6/`). ELF = `cmp` against
`stats-lowering-mem/base.elf`. 8 GiB = `lowering-mem-fit.sh`, for kept steps.

### base: series baseline (2026-12-11)

| step | wall (s) | Δ wall (s) | user (s) | max RSS (kB) | Δ RSS (GiB) | MLIR pipeline (s) | LLVM backend (s) | ELF | 8 GiB | verdict |
|---|---|---|---|---|---|---|---|---|---|---|
| base | 54.80 | — | 636.38 | 11,245,848 (10.72 GiB) | — | 5.08 | 46.70 | 135,896,568 B | OOM at 8.9 s | baseline |

Run `20261211-112443-mem-base`; snapshot `mem-base`. The tree is span-gc-linear plus PR #42, and
its ELF is byte-identical to the PR #42 run's. Its RSS is within 1 MiB of that run's
(11,244,912 kB), so the RSS floor of §4 is generous.

### M1: a scalable allocator (kept: jemalloc)

| step | wall (s) | Δ wall (s) | user (s) | max RSS (kB) | Δ RSS (GiB) | MLIR pipeline (s) | LLVM backend (s) | ELF | 8 GiB | verdict |
|---|---|---|---|---|---|---|---|---|---|---|
| M1a mimalloc | 51.19 | −3.61 | 565.45 | 11,012,640 (10.50 GiB) | −0.22 | 3.66 | 43.82 | identical | — | REJECT (RSS in floor) |
| M1a + `MIMALLOC_PURGE_DELAY=0` (diag) | 54.55 | −0.25 | 599.35 | 10,736,736 (10.24 GiB) | −0.48 | — | — | identical | — | diagnostic only |
| **M1b jemalloc** | **47.66** | **−7.14** | 570.25 | **6,146,252 (5.86 GiB)** | **−4.86** | 2.99 | 41.93 | identical | **FITS** (6.13 GiB, 47.4 s) | **KEEP** |

Runs `20261211-112819-mem-M1` and `20261211-113746-mem-M1b`. Snapshots `mem-try-M1` (mimalloc),
`mem-try-M1b`, `mem-keep-M1`. The diagnostic was one `envrun.sh` leg.

- **Change:** a cache option `ECO_BOOT_ALLOCATOR` (`system`, `mimalloc` or `jemalloc`; default
  `jemalloc`) in the top-level `CMakeLists.txt` picks eco-boot-native's allocator in the dynamic
  Linux build.
  - jemalloc 5.3.0 comes from its release tarball via `ExternalProject`, built static with no
    prefix, and linked whole-archive.
  - Its options are baked in through `malloc_conf`: `background_thread:true,dirty_decay_ms:1000,
    muzzy_decay_ms:0`. `eco-boot.cpp` skips its glibc `mallopt` calls when either allocator is in.
- **Why mimalloc failed:** a free from another thread goes on the page's thread-free list, and only
  the owning thread collects it. The clones and the MLIR are allocated on pool threads, which sit
  idle while the workers run. So the trace stayed at 9.4–9.9 GiB from 9 s to 27 s, and only fell to
  ~5 GiB as the worker threads exited.
- **Why jemalloc works:** frees go back to the arena, and its background thread purges them.
- **Side effect:** the MLIR pipeline went 5.08 → 2.99 s. Under glibc it was bound on the malloc
  lock; gc-free leaf propagation alone went 1.73 → 0.05 s.
- The release `eco` (static musl) already uses mimalloc. It would show the same stranding, and is
  outside this loop.

### M2: workers clone their own partition (rejected)

| step | wall (s) | Δ wall (s) | user (s) | max RSS (kB) | Δ RSS (MiB) | ELF | 8 GiB | verdict |
|---|---|---|---|---|---|---|---|---|
| M2 | 47.60 | −0.06 | 566.32 | 6,130,824 | −15 | identical | — | REJECT (RSS in floor) |

Run `20261211-114324-mem-M2`; snapshot `mem-try-M2`, patch `stats-lowering-mem/M2.patch` (345 lines).
- **Change:** `buildPartitions` kept its plan in a `PartitionCloner`. Each worker cloned its own
  partition and then counted down a `std::latch`. The source teardown waited on the latch.
- **Why flat:** jemalloc returns a cross-thread free to the arena that owns the memory, so who
  allocates the clone no longer matters. Under glibc, or mimalloc, this was the fix that
  investigators B and D predicted.

### M3: purge freed memory at phase points (rejected)

| step | wall (s) | Δ wall (s) | user (s) | max RSS (kB) | Δ RSS (MiB) | ELF | 8 GiB | verdict |
|---|---|---|---|---|---|---|---|---|
| M3-diag `dirty_decay_ms:0` | 57.24 | +9.58 | 683.49 | 6,226,364 | +78 | identical | — | diagnostic only |
| M3 | 47.88 | +0.22 | 568.62 | 6,104,340 | −41 | identical | — | REJECT (RSS in floor) |

Run `20261211-115219-mem-M3`; snapshot `mem-try-M3`.
- **Change:** a `releaseFreedMemory` helper: jemalloc's `arena.4096.purge` through a weak
  `mallctl`, or else glibc's `malloc_trim(0)`. It was called by the teardown thread after the erase
  and by each worker after freeing its MLIR.
- **Why it cannot win:** the diagnostic leg, with every free purged at once, was 9.6 s slower and
  no smaller. Under jemalloc the peak is live data, not freed memory held back.

### M4: move owned functions into their partition (kept under amendment 1)

| step | wall (s) | Δ wall (s) | user (s) | max RSS (kB) | Δ RSS (MiB) | ELF | 8 GiB | verdict |
|---|---|---|---|---|---|---|---|---|
| M4 | 47.23 | −0.43 | 566.52 | 6,057,800 | −86 | identical | FITS (RSS 6.01 GiB; cgroup `memory.peak` 7.17 GiB) | KEEP |

Run `20261211-115510-mem-M4`; snapshots `mem-try-M4` and `mem-keep-M4`.
- **First verdict, then reversed:** rejected under the 256 MiB floor, then kept under
  amendment 1, at the user's review.
- **Change:** the parallel clone in `buildPartitions` no longer clones role-1 (owned) symbols. It
  records each one with its anchor, the last op made in the partition before it. A serial pass then
  moves each owned op out of the source module, after its anchor, and adds the solo
  inline-threshold passthrough there.
  - The moves are serial because they all unlink from the one source block.
  - They run after every clone, because other partitions' import copies and fact checks read the
    owned ops.
- **Effect:** the split step went 0.45 → 0.29 s, and the source plus a full copy of it no longer
  coexist. The peak, after translation, mostly does not overlap that window, hence only −86 MiB.
- The cgroup's `memory.peak` counts page cache too (the partition `.o` files in /tmp), so the
  8 GiB margin is ~0.8 GiB, not ~2 GiB.

### M5: erase dead functions at the eco level (rejected)

| step | wall (s) | Δ wall (s) | user (s) | max RSS (kB) | Δ RSS (MiB) | ELF | 8 GiB | verdict |
|---|---|---|---|---|---|---|---|---|
| M5 | 47.00 | −0.66 | 565.16 | 6,143,876 | −2 | **differs** (135,887,800 B, −8,768 B) | — | REJECT (RSS flat) |

Run `20261211-115900-mem-M5`; snapshot `mem-try-M5`. Measured against `mem-keep-M1`, before
amendment 1.
- **Change:** an erase-only, eco-level mode of the reachability pass
  (`createEcoEarlyReachabilityPass`). It runs after `EcoSpanTemplate` and erases unreached
  `func.func` definitions.
- **Effect:** the MLIR pipeline went 2.99 → 2.78 s.
- **Why flat:** `EcoReachability` already erases the dead symbols at the end of the pipeline,
  before the split. The pipeline peaks at 2.26 GiB (M1 trace), far below the 5.8 GiB peak in the
  workers, so freeing them earlier cannot move the peak.
- **ELF differs:** it is 8.8 KB smaller, so the early pass erases something the late one keeps,
  or it changes generated names. Not investigated, since the step is rejected. Taking it up as a
  speed step would need that answered first.

### M6: don't import `$cap` copies the worker would drop (kept)

| step | wall (s) | Δ wall (s) | user (s) | max RSS (kB) | Δ RSS (MiB) | ELF | 8 GiB | verdict |
|---|---|---|---|---|---|---|---|---|
| M6 (2× margin) | 46.64 | −0.59 | 558.28 | 5,798,548 | −253 | identical | FITS (cgroup 7.07 GiB) | KEEP |
| M6b (no margin) | 46.82 | +0.18 vs M6 | 552.13 | 5,691,280 | −105 vs M6 | identical | — | KEEP |
| **M6c** (M6b + eager export) | **46.80** | +0.16 vs M6 | 552.14 | **5,608,140** | −190 vs M6, **−449 vs M4** | identical | FITS (RSS 5.45 GiB; cgroup 6.98 GiB) | **KEEP** (final M6) |

Runs `20261211-120420-mem-M6`, `20261211-120931-mem-M6b`, `20261211-121220-mem-M6c`. Snapshots
`mem-keep-M6` and `mem-keep-M6c`; patch `stats-lowering-mem/M6.patch` (M4 → M6c).
- **Change:** `buildPartitions` computes, per `$cap` definition over `capInlineMaxInsts()` ops, a
  lower bound on its LLVM instruction count. Not counted:
  - constant-like ops, `addressof`, `undef`, `poison` and `zero`;
  - side-effect-free, region-free ops whose operands all fold (IRBuilder folds those to constants
    in translation);
  - `llvm.intr.dbg.*`.
- A `$cap` whose bound exceeds the limit is not imported (the partition declares it), and the import
  closure does not walk through it. The worker would only have dropped the copy back to a
  declaration.
- M6 used a 2× margin; M6b dropped it, with the ELF still identical.
- **The M6c guard:** a skipped `$cap` is exported eagerly, not late.
  - Without the guard, if the bound were ever wrong, the owner could inline and delete a body that
    other partitions now only declare, and the link would fail.
  - When the bound is right, such a body is never deleted, so the bytes are the same.
- **Noise note:** M6b and M6c differ only in that guard and measured 81 MiB apart. The M6c tree's
  fit run measured 105 MiB below its own timed run. RSS noise in this regime is ~±100 MiB, not the
  12 MiB amendment 1 assumed.

### M7: rebalance the straggler, more partitions than workers (kept, codegen-changing)

| step | wall (s) | Δ wall (s) | user (s) | max RSS (kB) | Δ RSS (MiB) | ELF | 8 GiB | verdict |
|---|---|---|---|---|---|---|---|---|
| M7a: admission, 16 at once | 47.90 | +1.10 | 544.04 | 5,443,748 | −160 | identical | — | REJECT (wall over tolerance) |
| M7b: + big functions solo in LPT | 51.14 | +4.34 | 544.69 | 5,539,412 | −67 | differs | — | REJECT (wall) |
| M7-d1 (diag): M7b, no limit | 32.60 | −14.20 | 553.99 | 5,757,348 | +146 | differs | — | diagnostic |
| M7-d2 (diag): M7b, N=48, 24 at once | 31.64 | −15.16 | 536.42 | 5,377,912 | −225 | differs | — | diagnostic |
| M7-d3 (diag): M7b, N=96, 24 at once | 33.53 | −13.27 | 520.31 | 4,354,804 | −1,236 | differs | — | diagnostic |
| **M7c**: M7b + auto N = min(4×cores, fns/800), cores at once | **33.60** | **−13.20** | 520.04 | **4,382,544** | **−1,209** | differs (135,904,984 B) | **FITS** (RSS 4.19 GiB; cgroup 4.64 GiB) | **KEEP** (codegen-changing) |

Runs `20261211-122027-mem-M7a`, `20261211-122328-mem-M7b`, `20261211-123702-mem-M7c`; the
diagnostics are `envrun.sh` / direct legs. Snapshots `mem-try-M7a`, `mem-try-M7b` and
`mem-keep-M7c`; patch `stats-lowering-mem/M7.patch` (M6c → M7c).
- **Diagnosis** (`ECO_MLIR_SPLIT_OWNERS` plus per-thread timeline):
  - The partitions' op counts were balanced to 3 ops (265,933–265,936).
  - Partition 0 spent 23.9 s in emit and 11.3 s in opt, against a typical ~10 s and ~9 s. It owns
    `renderLssReport` (35,618 ops, the largest function).
  - Partition 1 (`toReport`, 32,650 ops) spent 13.8 s in emit. Functions of ~21k ops were normal.
  - Code generation is steeply superlinear in function size near the top.
- **Change, in three parts:**
  1. In LPT, a function over a tenth of the average partition load counts as a whole partition's
     worth, so it gets a partition (almost) to itself (`ECO_SPLIT_SOLO_BIG=0` turns this off).
  2. `WorkerGate` admits workers in partition order, at most `ECO_SPLIT_MAX_WORKERS` (default:
     hardware threads) at once.
  3. `choosePartitionCountForCount` auto makes min(4 × cores, functions / 800) partitions,
     instead of min(cores, functions / 2000): 96 instead of 24 here.
- **Why it works:** after the rebalance, `renderLssReport` alone takes ~27 s (opt 5.4 s, emit
  19.5 s), and every other partition is short. So 96 small partitions run 24 at a time with no wave
  penalty, each holding a quarter of the LLVM IR it did.
- **Why M7a and M7b lost:** with N equal to the core count, a limit below N makes a second wave.
- **Owed:** codegen-changing. The ELF differs because ownership, exports and per-partition inlining
  context changed. The produced compiler runs (`--version`). The §5 gates, and a recursive-tax
  check (the produced compiler's speed), are owed before this ships.
- **After M7c, where the peak is** (trace): a 3.9–4.1 GiB plateau from 6 s to 14 s. It is mostly
  the MLIR of the 72 partitions waiting for admission, plus 24 workers' LLVM IR.

### M8: compact marker calls (kept)

| step | wall (s) | Δ wall (s) | user (s) | max RSS (kB) | Δ RSS (MiB) | ELF | 8 GiB | verdict |
|---|---|---|---|---|---|---|---|---|
| M8 | 33.47 | −0.13 | 517.78 | 4,169,080 | −208 | identical to M7c | FITS (RSS 4.00 GiB; cgroup 4.55 GiB) | KEEP |

Run `20261211-131151-mem-M8`; snapshots `mem-try-M8` and `mem-keep-M8`; patch
`stats-lowering-mem/M8.patch`.
- **ELF identity:** the reference is the same binary run with `ECO_SPLIT_COMPACT_CALLS=0` (the
  M7c path), kept as `stats-lowering-mem/m7c.elf`, 135,904,984 B like M7c's own run.
- **Sizing,** from a temporary census at split time:
  - 1.42 M `llvm.call` ops hold ~626 MB of the module's ~1.59 GB of op storage. The cause is a
    320-byte properties struct with room for every optional call attribute, against a 64-byte
    `Operation`.
  - The top callees are markers: `__eco_resolve_fwd` 383k, `__eco_hptr_to_slot` 263k,
    `__eco_slot_to_hptr` 254k, `__eco_alloc_inline` 114k.
  - The first attempt, `--mlir-print-ir-after-all`, was killed after 25 min: it prints the module
    after every per-function pass.
- **Change, in `lowerMlirSplit`, before partitioning:**
  - `compactCalls` replaces every plain `llvm.call` to a function the module only declares with an
    unregistered `eco.mcall`: operands, results and a `callee` attribute, with no properties. It
    takes 80 ms, in parallel chunks.
  - Plain means no discardable attributes, no operand bundles, C calling convention, no tail-call
    kind, no fastmath, and no other inherent attribute.
  - `CompactCallTranslation`, an `LLVMTranslationDialectInterface` attached to the eco dialect,
    translates `eco.mcall` with the same `CreateCall` that `llvm.call`'s translation makes for a
    call with default properties.
  - Calls to defined functions stay `llvm.call`, so the symbol graph's call edges, and with them
    every partitioning decision, are unchanged. `ECO_SPLIT_COMPACT_CALLS=0` turns it off.
- **Scope:** it touches only the split path, after the last MLIR pass. The JIT and single-partition
  paths never see `eco.mcall`.

## 8a. Series result (2026-12-11)

| | base | final (M1 + M4 + M6 + M7 + M8) | change |
|---|---|---|---|
| wall | 54.80 s | 33.47 s | −21.3 s (−39 %) |
| user CPU | 636.38 s | 517.78 s | −19 % |
| max RSS | 10.72 GiB | 3.98 GiB | −6.74 GiB (−63 %) |
| 8 GiB cgroup | OOM at 8.9 s | FITS, cgroup peak 4.55 GiB | |

- **Kept:** M1 (jemalloc), M4 (move owned functions), M6 (skip big `$cap` imports), M7 (solo
  big functions; 4× cores partitions, cores at once), M8 (compact calls).
- **Rejected:** M2, M3, M5 (flat under jemalloc), plus M7a and M7b (wall).
- **Codegen-changing:** only M7. The final ELF equals M7c's.
- **Full gate GREEN (2026-12-11, on the user's go):**
  - `full`: JIT E2E 3,425/0 and JS E2E 351/0, plus the Node addon and driver CLI tests.
  - `elm-tests` 22,535/0.
  - `bootstrap`: all 15 stages, including the Stage 8c native fixed point with the M7-lowered
    compiler.
  - `check` 3,425/0, `run-aot-e2e` 1,643/0, `run-js-kernel-override-tests` 33/0, `stress` 115/0.
  - **Still not run:** the recursive-tax measurement (the produced compiler's own speed) and the
    ECO_HEAP_VALIDATE suite.
- **What the gate was owed for (§5):**
  - **Gates:** `check` E2E and unit tests. M7 changes `choosePartitionCountForCount`, which
    `eco make` and the tests' split path use too.
  - **Bootstrap fixed point:** compile the compiler with the M7 output and require the same MLIR.
  - **Recursive tax for M7:** the produced compiler's own speed, since partitions now have a
    quarter of the functions for local inlining.
- **Follow-ups, not taken:**
  - *Lazy clone at admission* (M2 revisited): waiting partitions hold their MLIR through the
    plateau, but M4 moves owned bodies out at plan time, so import copies would have to be cloned
    before their owner's partition is freed.
  - *Why M5 changed the ELF.*
  - *The release `eco`* is static musl with mimalloc, which M1a showed strands memory the same
    way. Its lowering was not measured here.

## 9. Summary

| step | wall (s) | Δ wall (s) | user (s) | max RSS (GiB) | Δ RSS (GiB) | ELF | 8 GiB | verdict | ref |
|---|---|---|---|---|---|---|---|---|---|
| base | 54.80 | — | 636.38 | 10.72 | — | base | OOM | baseline | — |
| M1a mimalloc | 51.19 | −3.61 | 565.45 | 10.50 | −0.22 | identical | — | REJECT | base |
| M1b jemalloc | 47.66 | −7.14 | 570.25 | 5.86 | −4.86 | identical | FITS | KEEP | base |
| M2 clone on worker | 47.60 | −0.06 | 566.32 | 5.85 | −0.015 | identical | — | REJECT | M1 |
| M3 purge at phases | 47.88 | +0.22 | 568.62 | 5.82 | −0.040 | identical | — | REJECT | M1 |
| M4 move owned fns | 47.23 | −0.43 | 566.52 | 5.78 | −0.084 | identical | FITS | KEEP (amend. 1) | M1 |
| M5 early dead-fn erase | 47.00 | −0.66 | 565.16 | 5.86 | −0.002 | differs | — | REJECT | M1 |
| M6c skip big `$cap` imports | 46.80 | −0.43 | 552.14 | 5.35 | −0.43 | identical | FITS | KEEP | M4 |
| M7a admission 16 | 47.90 | +1.10 | 544.04 | 5.19 | −0.16 | identical | — | REJECT | M6c |
| M7b + solo big fns | 51.14 | +4.34 | 544.69 | 5.28 | −0.07 | differs | — | REJECT | M6c |
| M7c + 4×cores partitions | 33.60 | −13.20 | 520.04 | 4.18 | −1.17 | differs | FITS | KEEP (codegen-changing) | M6c |
| M8 compact calls | 33.47 | −0.13 | 517.78 | 3.98 | −0.20 | identical to M7c | FITS | KEEP | M7c |
