# M6 — audit log

Dated entries, newest last. Each records what was checked against which tree, the verdicts, and
every change to the model. A canary re-audit (parent plan §7.4) adds an entry here quoting the new
hash prefix. The canary is not built yet.

## 2026-09-28 — first implementation

**Tree:** 2026-09-28, post-7c, with the compiled-out `ECO_TLA_TRACE` hooks that landed in
`GCHelperPool.cpp`, `OldGenSpace.cpp` and `ThreadLocalHeap.cpp` during this work (they moved lines
by up to 20 and change no step; MAPPING.md cites a 23:40 snapshot). More hooks landed overnight
(`OldGenSpace.cpp` about +80 lines, `PageWork.cpp` +20 to +40 by 02:30 on 2026-09-29); they too
add only `ECO_TLA_TRACE` lines, so the model is unaffected and the function names stay the
anchors. **Tools:** the dev image:
tla2tools 1.8.0 (TLC 2026.09.25 rev 8f4bc8b). **Machine:** shared, loaded; quick rows ran 2 at a
time with 2 workers, deep rows one at a time with 4 workers.

### Results

Quick tier: **43/43 as expected in 77 s** (`run_models.py --model M6 --jobs 2 --workers 2`). The
state counts are TLC's distinct states; times are TLC's own.

| Configuration | Expected | Result | States | Time |
|---|---|---|---|---|
| `pool_basic` | pass | pass | 8,672 | 6 s |
| `pool_mut_fork` | pass | pass | 23,984 | 7 s |
| `pool_host_fork_parent` | pass | pass | 29,192 | 10 s |
| `pool_host_fork_stranded` | violates `ChildNoStranded` (CR-003) | as expected | 368 | 2 s |
| `pool_host_fork_locks` | violates `ChildLocksFree` (CR-015) | as expected | 238 | 1 s |
| `pool_host_fork_fix_drain` | violates `ChildNoStranded` | as expected | 254 | 1 s |
| `pool_host_fork_fix_post` | violates `ChildNoStranded` | as expected | 397 | 1 s |
| `pool_host_fork_fix_both` | pass | pass | 11,880 | 8 s |
| `pool_host_fork_tm_first` | pass | pass | 10,012 | 7 s |
| `pool_host_fork_tm_last` | violates `MutatorProgress` | as expected | 6,276 | 4 s |
| `pool_host_child_hang` | violates `HostChildProgress` (CR-015, CR-003) | as expected | 9,308 | 4 s |
| `pool_host_child_fix_both` | violates `HostChildProgress` (CR-015) | as expected | 5,508 | 4 s |
| `pool_host_child_guard` | pass | pass | 7,696 | 4 s |
| `pool_host_child_fix_all` | pass | pass | 10,556 | 4 s |
| 6 M6a mutants | each its target | each as expected | 504 – 22,352 | 1 – 4 s |
| `gangs_episode` | pass | pass | 1,574 | 1 s |
| `gangs_mut_fork` | pass | pass | 4,668 | 3 s |
| `gangs_mut_fork_mark_first` | pass | pass | 4,668 | 2 s |
| `gangs_mut_fork_1cpu` | pass | pass | 2,896 | 2 s |
| `gangs_host_fork_safe` | pass | pass | 17,838 | 4 s |
| `gangs_host_fork_1cpu` | pass | pass | 11,716 | 3 s |
| `gangs_host_fork` | violates `ClosingFinished` (CR-005) | as expected | 14,325 | 2 s |
| `gangs_host_fork_1cpu_closing` | violates `ClosingFinished` (CR-005) | as expected | 8,806 | 2 s |
| `gangs_host_fork_window` | violates `ChildHeldAny` (CR-004 window) | as expected | 618 | 1 s |
| `gangs_two_gangs_window` | violates `ChildHeldTenure` (CR-013 window) | as expected | 2,912 | 1 s |
| `gangs_host_fork_stall` | violates `StopWaitsOwnEpisode` (CR-023) | as expected | 2,927 | 1 s |
| `gangs_host_fork_fix_closing` | pass | pass | 17,838 | 5 s |
| `gangs_exit` | pass | pass | 2,074 | 2 s |
| `gangs_exit_host_fork` | pass | pass | 19,622 | 5 s |
| 9 M6b mutants | each its target | each as expected | 63 – 18,275 | 0 – 3 s |

Deep tier (`tla-check-deep`), one row at a time, 4 workers, under the machine's deep-run lock:

**18/18 as expected.** Every deep row is small: the slowest took 97 s.

| Configuration | What it stretches | Expected | Result | States | Time |
|---|---|---|---|---|---|
| `pool_deep_2workers` | 2 workers, 4 operations, the mutator forks | pass | pass | 171,680 | 1 min 14 s |
| `pool_deep_2workers_host` | 2 workers, 4 operations, host fork | pass | pass | 222,240 | 1 min 33 s |
| `pool_deep_ops6_host` | 6 operations, host fork | pass | pass | 53,280 | 16 s |
| `pool_deep_fix_all_2workers` | resolution (b), 2 workers, 5 operations, host child uses the pool | pass | pass | 185,360 | 37 s |
| `pool_deep_tm_first_2workers` | the `thread_mutex_` handler alone, same bounds | pass | pass | 192,808 | 30 s |
| `gangs_deep_host_fork_mark_first_safe` | `host_fork_safe`, prepare order `mark_first` | pass | pass | 11,225 | 2 s |
| `gangs_deep_host_fork_mark_first` | `host_fork`, `mark_first` | violates `ClosingFinished` (CR-005) | as expected | 10,890 | 1 s |
| `gangs_deep_host_fork_steps2` | host fork, 2 minor ends before the closing | pass | pass | 21,207 | 2 s |
| `gangs_deep_two_gangs` | 7c collector as a second gang, host fork | pass | pass | 88,795 | 6 s |
| `gangs_deep_two_gangs_mut` | two gangs, the mutator forks (+ `ChildHeldTenure`) | pass | pass | 23,166 | 5 s |
| `gangs_deep_b2_episode` | B = 2, no fork, 2 minor ends | pass | pass | 8,952 | 1 s |
| `gangs_deep_b2_host_fork_safe` | B = 2, host fork | pass | pass | 88,427 | 9 s |
| `gangs_deep_b2_mut_fork` | B = 2, the mutator forks | pass | pass | 23,636 | 6 s |
| `gangs_deep_1cpu_two_gangs` | one CPU, two gangs, 2 minor ends, host fork | pass | pass | 103,042 | 9 s |
| `gangs_deep_wide` | two gangs, B = 2, 2 minor ends, host fork | pass | pass | 645,675 | 1 min 29 s |
| `gangs_deep_wide_mark_first` | as `wide`, `mark_first` | pass | pass | 528,339 | 1 min 4 s |
| `gangs_deep_wide_mut` | as `wide`, the mutator forks | pass | pass | 197,658 | 42 s |
| `gangs_deep_wide_exit` | as `wide`, plus the mutator's `exit()` | pass | pass | 782,327 | 1 min 37 s |

### Negative controls (rule A6)

Every invariant and property has at least one configuration that TLC rejects with its name. Each
counterexample was read, to check that it is the intended story and not another path.

| Target | Negative control | Shortest behaviour TLC reported | Intended story? |
|---|---|---|---|
| `PoolRunOnce` | `no_dequeue` | post j1; the worker takes, runs and finishes it; takes it again (`runs` = 2) | yes (plan §5) |
| `WaitSeesDone` | `wait_no_recheck` | post j1, post j2; the worker takes j1; wait on j2 blocks; j1's notify wakes it with j2 Posted | yes |
| `ParentJobsFinish` | `no_start` | post j1; no worker ever starts | yes |
| `MutatorProgress` | `lost_wakeup` | post j1; the worker takes it; wait: `WR_Lock` sees Running and holds `m`; the worker writes Done without `m` and notifies nobody; `WR_Block`; stuck | yes, exactly |
| `ChildProgress` (M6a) | `child_keeps_started` | post (workers start), fork, post in the child (no worker starts: `started_` still set), wait; stuck | yes (needs 4 operations) |
| `HostChildProgress` | `guard_after_tm`; also `pool_host_child_hang` | the mutator takes `thread_mutex_`; another thread forks; the child's first allocator call blocks on it for ever | yes |
| `ChildNoStranded` | `pool_host_fork_stranded` (CR-003) | below | yes |
| `ChildLocksFree` | `pool_host_fork_locks` (CR-015) | below | yes |
| `LJ_RunningExact` | `running_after_notify` | `U_Launch`, `L_Lock`: `gen` = 1 with `running` false (2 steps) | yes, exactly |
| `LJ_JoinExact` | `join_no_wait` | the member starts; the closing run marks everything; `Reap(TRUE)` clears `running` while the member is still in `Mark` (45 states) | yes |
| `ExitSafe` | `join_no_wait_exit` | launch; the mutator exits: stop, no wait, `exited`; the launched member then starts | yes (the member starts after `exit`, a variant of the plan's) |
| `ChildHeapSafe` | `no_stop_in_prepare` | launch; the mutator forks; the member takes an entry before prepare locks `m_`; child | yes, exactly |
| `LJ_RunJoined` | `run_no_wait` | closing run; mutator and member mark; the mutator finds done and returns while the member is still in `Mark` | yes |
| `HandoffClean` | `run_no_wait_handoff` | closing run; the member takes an entry; another thread's stop; the mutator leaves on the stop, reaps None, drains the deques, and reaches the handoff while the member still holds the entry | yes, exactly |
| `ParentProgress` | `join_in_run` | the forker holds the gang's `m_` and waits for `run_m_`; the mutator holds `run_m_` and waits in `join` for the gang's `m_` (the plan's §1 item 7 chain) | yes, exactly |
| `LaunchIdle` | `relaunch_unreaped` | t0 launch; the first minor's reap returns early (not finished); the relaunch reaches `L_Lock` with `running` set | yes |
| `ChildProgress` (M6b) | `child_no_unlock` | the mutator forks; the child's first reap blocks in `join` on the gang `m_` its own prepare took | yes |
| `ClosingFinished` | `gangs_host_fork` (CR-005) | below | yes |
| `ChildHeldAny` | `gangs_host_fork_window` (CR-004) | below | yes |
| `ChildHeldTenure` | `gangs_two_gangs_window` (CR-013) | below | yes |
| `StopWaitsOwnEpisode` | `gangs_host_fork_stall` (CR-023) | below | yes |

### Register entries: the counterexamples

"Host" is any thread other than the heap's mutator: an embedding host, or a second heap's mutator
forking with `Process.cpp`.

- **CR-003 → Reproduced** (`pool_host_fork_stranded`, 10 states). The mutator takes
  `thread_mutex_` and CASes j1 Idle → Posted (outside `m_`). The host drains (`outstanding` is 0:
  j1 is not queued yet), locks `m_` and forks. The child holds j1 Posted, in no queue, with no
  thread to post it. TLC's shortest path is the **CAS window**, not the register's
  drain-then-post story; the register's story is `pool_host_fork_fix_post` (10 states: the post
  completes between the drain and the lock, and `atforkChild` empties the queue). Both windows are
  in the code as built. A Running job is stranded the same way (the worker does not exist in the
  child).
- **CR-003's candidate fixes.** Drain under `m_` alone fails through the CAS window
  (`fix_drain`, 9 states). The CAS under `m_` alone fails through the drain/lock window
  (`fix_post`). Both together pass (`fix_both`, 11,880 states). **So does a `thread_mutex_` atfork
  handler whose prepare runs before the pool's** (`tm_first`, 10,012 states, deep with two workers
  and five operations: 192,808): every post and wait holds `thread_mutex_`, so while the forker
  holds it no post is between its CAS and its enqueue, and none can start after the drain.
- **CR-015 → Reproduced** (`pool_host_fork_locks`, 9 states). The mutator takes `thread_mutex_`
  to post; the host forks. The child inherits `thread_mutex_` held by a thread that does not exist.
  `pool_host_child_hang` (14 states) shows the consequence: the child's first allocator call, or
  its `exit()` (`~Allocator` locks `thread_mutex_` and drains), blocks for ever
  (`HostChildProgress`). With CR-003 fixed and no `thread_mutex_` handler the child still hangs
  (`pool_host_child_fix_both`).
- **The `thread_mutex_` handler's order matters** (`pool_host_fork_tm_last`, 11 states, violates
  `MutatorProgress`). If its prepare runs **after** the pool's, the forker holds `m_` and waits for
  `thread_mutex_`, while the mutator holds `thread_mutex_` and waits for `m_` in `post`: a parent
  deadlock. The handler must be registered after the pool's (for example right after
  `pool.configure` in `Allocator::rebuildPageWork`), so that its prepare runs first.
- **CR-005 → Reproduced** (`gangs_host_fork`, 46 states; `gangs_host_fork_1cpu_closing`, 42;
  deep `mark_first`). The host's `stopAllForFork` sets the episode's stop and waits. The member has
  not finished, so the ordinary step's `reapBackground(false)` and then `closingFinish`'s own return
  early (Running, not finished): no relaunch. The closing run's members see the stop and leave; the
  run returns; `reapBackground(true)` joins (the member exits on the stop); `done` is false, so
  `bg_ep_ = None` and `assert(bg_ep_ == Finished)` fails in the **parent**. **The window is wider
  than the register says:** any foreign stop whose members have not finished when `closingFinish`
  starts, not only a stop during the join. It also fires on one CPU (inline closing, no `run_m_`).
  With the candidate fix (`closingFinish` accepts None and drains) the parent is correct:
  `ClosingFinished` and `HandoffClean` pass (`gangs_host_fork_fix_closing`).
- **CR-004 → window confirmed** (`gangs_host_fork_window`, 15 states). The host takes the registry
  and runs `stopAllForFork` while the gang is not running (nothing to stop); the mutator launches;
  the member takes an entry into its ring; the host locks `m_` and forks. In the child the entry
  is in a dead thread's ring. **The window is wider than the register says: any launch** between
  `stopAllForFork` and the `m_` lock, not only a relaunch after the stop (TLC's path is a t0
  launch; before a gang's very first launch the code's constructor would block on the registry, so
  the path is real for every later cycle's t0, and the relaunch path is real always). It is
  **harmless**: `ChildHeapSafe` (a child forked by the mutator loses nothing) holds in every
  mutator-fork configuration, quick and deep, both prepare orders, one CPU, two gangs, B = 2. A
  host's child has no mutator for the heap (HEAP_007). Proposed: **Not-a-bug**, with the step-7
  guard.
- **CR-013 → window confirmed at the gang level** (`gangs_two_gangs_window`, 17 states, violates
  `ChildHeldTenure`): the same launch-in-the-window path for the 7c collector (the tenure launch at
  the pause's end, then the member takes an item). What the child's teardown does with the orphan
  job is M5's.
- **CR-023 → Reproduced** (`gangs_host_fork_stall`, 24 states). The host's `stopAndJoin` stops
  generation 1 and waits. The member exits; the mutator's own join wins, reaps None and relaunches
  generation 2 (fresh control, `finished_ = 0`) while the host still waits in `joinLocked`. The
  host now waits for an episode it did not stop. Nothing is lost: `ParentProgress` holds in every
  host-fork configuration.
- **CR-024 → still Confirmed.** `GCHelperPool.hpp:235` still says "registered at the first
  launch"; the constructor registers (GHP:510-522). The model follows the code.
- **CR-008.** The fork harness needs, besides the host fork and the `exit()` arm: a host fork while
  a relaunch is due (CR-004 / CR-013 / CR-023), and a stop that lands before `closingFinish`
  (CR-005).

### Plan §9 step 7: the two resolutions, modelled

**(a) "fork without exec only from the heap's mutator, one mutator", with a guard.**
- The supported case holds everywhere: every `Forker = "mut"` configuration passes, including
  `ChildNoStranded`, `ChildLocksFree`, `ChildHeapSafe`, `ChildProgress` in both modules (the child
  continues the pool and the cycle), both prepare orders, one CPU, two gangs, B = 2.
- The guard (`GUARD = "before_tm"`: the child aborts its first use of a heap it does not own)
  makes a host's child terminate (`pool_host_child_guard` passes). **It must run before
  `thread_mutex_` is taken**: checked after it, the child still hangs on the dead mutator's
  `thread_mutex_` (`guard_after_tm` violates `HostChildProgress`). It must also cover `exit()`:
  `~Allocator` takes `thread_mutex_` first (A:221).
- **The guard does not cover CR-005 or CR-023: both are in the parent.** A foreign fork still
  aborts the parent's closing (`gangs_host_fork` is unchanged by a child-side guard) and can stall
  the fork's prepare for an episode. Under (a) they become "unsupported, but the parent aborts
  with an unrelated assert". A clear message needs a prepare-side check (the forking thread is not
  the owner of a running gang), or CR-005's fix anyway.

**(b) Fix all three.**
- `FIX = "all"` (post's CAS and the drain under `m_`, plus a `thread_mutex_` handler whose prepare
  runs first) passes everything with a host child that uses the pool (`pool_host_child_fix_all`;
  deep with two workers and five operations, 185,360 states). `closingFinish` accepting None
  passes (`gangs_host_fork_fix_closing`).
- **The `thread_mutex_` handler alone fixes both CR-003 and CR-015** (`tm_first`), if its prepare
  runs before the pool's; the other order deadlocks the parent (`tm_last`). It adds lock-order
  edges: the forker holds the gang registry, every gang's `m_` and `run_m_` (gang prepares run
  first) when it takes `thread_mutex_`. `~Allocator` (and the test-only `reset`) hold
  `thread_mutex_` while `~OldGenSpace` / `~GCBackgroundGang` take a gang's `m_` and the registry.
  That cycle needs a fork during exit teardown; M7's lock-order model should check it before this
  fix lands.
- **(b) unmasks CR-013 at the child's `exit()`.** As built, a host child's `exit()` hangs on
  `thread_mutex_` (CR-015) before it reaches the heap teardown. With (b) it gets through
  `drainAll` to `thread_heaps_.clear()` → `tenureTeardown`, which runs the orphan tenure job on the
  dead mutator's heap (CR-013). So (b) still needs a child-side ownership check at teardown, which
  is (a)'s guard.
- CR-023 is a separate stall that neither resolution removes (fix candidates in the register).

**Verdict for the register:** the model supports (a) as the contract, with the guard placed before
`thread_mutex_` in every allocator entry and in `~Allocator`, plus CR-005's fix (or a prepare-side
refusal) for the parent. (b) is sound for the pool with the `thread_mutex_` handler first, but
still needs the guard for CR-013.

### Changes from the plan's sketch (plan §4.6), and why

1. **`ChildNoStranded` was wrong for a mutator's child.** The sketch's "Posted or Running ⇒ still
   queued" failed on `pool_mut_fork` (931 states): the child's own post, between its CAS and its
   enqueue, and a job the child's own worker dequeued. It now says "some live thread will move the
   job on" (`InFlight`: queued, run by a live worker, or between the live poster's CAS and
   enqueue). The property is defined after the translation (it reads `j`, `cur`, `ccur`).
2. **`ChildHeapSafe` / `ChildHeldAny` counted the child mutator's own ring.** A mutator's child
   runs the closing and holds entries legitimately. They now count dead threads' rings only
   (`DeadHeld`).
3. **The closing step reaps and relaunches first**, as `runCycleStepConcurrent` does before
   `closingFinish` (OGS:4705-4722). The sketch went straight from the loop to `closingFinish`.
   `Steps` counts the ordinary steps; with `Steps = 1` there are two fork points.
4. **One CPU** (`MarkThreads = 1`): `run(n ≤ 1)` runs the closing member inline with no
   `run_m_` (GHP:414-417), so the mark gang's prepare does not wait for it. The plan named this
   (§2.3) but its model used n = 2 only.
5. **The 7c collector** (`TwoGangs`): a second gang with `tenureJoin`'s orphan / join / stop paths
   and `tenureLaunch` at the pause's end, in registry order `[tn, cm]`. Gang state became
   functions over `{cm, tn}`. `B = 2` generalises the members.
6. **`launch`'s `assert` became the invariant `LaunchIdle`** with the mutant `relaunch_unreaped`
   (no `assert` is left). **`MaxGen` is gone**: generations are bounded by the run, and a binding
   bound would stall the mutator and fail `ParentProgress` spuriously.
7. **`spawned`** (ghost: this address space's worker threads exist) separates the threads from
   `started_`. Without it the mutant `child_keeps_started` could not be expressed: the child's
   workers were enabled by `started`.
8. **`Alive` guards** on every host step in M6a (the sketch's `H_Child` had none).
9. **New properties, each with a negative control:** `ChildProgress` (both modules: the sketch
   checked nothing about a mutator's child continuing), `HostChildProgress` (step 7),
   `LaunchIdle`, `ChildHeldTenure`, `StopWaitsOwnEpisode` (CR-023). `HandoffClean` also checks the
   deques (`closingFinish`'s `assert(markStackEmpty())`).
10. **Step-7 constants:** `FIX` gained `post_under_lock`, `tm_first`, `tm_last`, `all` (M6a) and
    `closing_accepts_none` (M6b); `GUARD` is new. `ChildUsesPool = TRUE` is used by the
    `pool_host_child_*` rows (the plan kept it FALSE because no property read the child host's
    progress; `HostChildProgress` does).
11. **Gang construction is not modelled** (every gang is registered from the start). See MAPPING
    §3; it only adds behaviours.

**Differences between the plan and the code** (the model follows the code):
- line drift after the trace hooks: `launchBackground` 4431 → 4444, `reapBackground` 4505 →
  4519, `closingFinish` 4569 → 4585 (assert 4599 → 4615), `runCycleStepConcurrent` 4660 → 4677
  (reap 4688 → 4705); `GCHelperPool.cpp` +1 to +20 (for example `running_` stores 612/625 →
  627/644, `stopAllForFork` 650 → 669); `ThreadLocalHeap.cpp` +2;
- the relaunch also happens in the closing step (item 3 above);
- the CR-004 and CR-005 windows are wider than the plan's timelines (above).

### Not detectable as modelled

- A `notify_all` → `notify_one` regression on the background gang's `cv_done_` (two possible
  waiters: the owner's `join` and a foreign `stopAndJoin`). The joins are plain `await`s. The
  smallest change that would catch it is a waiter set as `doneWaiters` is for the pool (plan §5).
- Memory orders (A4: `w_pool_done`, `w_running_chain`, W pending).

### Not done in this step

- Trace validation (plan §8) and the fork harness it needs (CR-008): later wave.
- The canary (`test/tla/manifest.txt`): later wave. The lines M6 needs are below.
- The W companions `w_pool_done`, `w_running_chain`.

### A9: the canary lines M6 needs (for the later wave)

- `file`: `runtime/src/allocator/GCHelperPool.cpp`, `runtime/src/allocator/GCHelperPool.hpp`
  (models M6, M7). These pin the A4 memory orders too: the `Done` store and the fast-path load
  (GHP:220, 239; `isDone`/`isIdle` hpp:56-57), `running_` (GHP:627, 644; `running()` hpp:258),
  `finished_pub_` (GHP:608, `finishedApprox` GHP:636).
- `region` (a `TLA-REGION` marker around each; models M6, plus the ones named):
  - `OldGenSpace.cpp`: `launchBackground` (M1, M2); `reapBackground` (M1); `stopBackground`;
    `closingFinish` (M1, M2); in `runCycleStepConcurrent`, the reap, the relaunch and the closing
    branch (M1); `~OldGenSpace`; the first lines of `OldGenSpace::reset` (the `stopAndJoin`);
    `ensureGang`; `resolveMarkThreads`, `resolveMinorThreads`, `resolveConcMarkThreads` (they
    decide `MarkThreads` and the prepare order);
  - `NurseryTenure.cpp`: `tenureLaunch`'s collector construction and launch (M5);
    `tenureConcLaunch`'s launch (M5); `tenureJoin`'s `running()` / `finishedApprox` / `join` /
    `stopAndJoin` / orphan decisions (M5); `tenureTeardown` (M5);
  - `ThreadLocalHeap.cpp`: in `minorGC`, the order `tenureJoin` → minor → `stepMarkCycle` →
    `TenureLaunchScope`; `~ThreadLocalHeap`'s `tenureTeardown` call;
  - `Allocator.cpp`: `~Allocator`; `onGCPauseEnd`; `drainHelperWork`; `rebuildPageWork` (the pool's
    configure = its atfork registration); the PageWork calls in `acquireOldGenBlock` and
    `releaseOldGenBlock` (M7);
  - `runtime/src/codegen/eco_entry.cpp`: `atexitPrintStats` and its `std::atexit` registration.
- `census`: `OldGenSpace.cpp`, `NurseryTenure.cpp`, `Allocator.cpp`, `ThreadLocalHeap.cpp`.
- `grep`, three separate patterns (no alternation) over `runtime/src`, `eco-kernel` and
  `elm-kernel`: `pthread_atfork`, `std::atexit`, `fork(`. A new registration or fork site
  changes the prepare order or the `Forker` premise.

## 2026-09-29 — wave 2: the fork harness and trace validation (plan §8, §9 step 8)

**Tree:** 2026-09-29, with the trace hooks of the other models. **Runtime edits:** compiled-out
hooks only (below); the production compile is unchanged: `GCHelperPool.cpp` preprocessed with
`build/`'s EcoRuntimeStatic flags differs from the hook-free text by exactly 19 `((void)0);` (one per
`M6_TRACE`), `OldGenSpace.cpp` not at all, and both compile.

### The fork harness (`test/gc-heap-tsan/fork_harness.cpp`, CR-008)

The real allocator (helper pool on, 5c on, asserts and validation on, the P1 census off: see
below), not under TSan. Each trial is its own process with a deadline; each child probes under
`alarm()`. Final runs (seed 1000; `gc-fork-harness <arm> 40 1000`, `mut` 20 trials; the relaunch
counts from the trace build, whose probe classifies CR-023 exactly):

| Arm | Forks | Result | Register |
|---|---|---|---|
| `mut` (the supported contract) | 302 | **302 clean**: every child finished its cycle, every rooted value checked, `exit()` returned | contract holds |
| `host` | 1,015 | 32 children blocked on `thread_mutex_` (3.2%); no stranded job seen on its own; 8 of 40 trials aborted (CR-005) | CR-015 |
| `host-exit` | 1,372 | 32 children hung in `~Allocator` (2.3%); 9 died by a signal (0.7%); 5 trials CR-005 | CR-015 / CR-003 at `exit()`; new (below) |
| `two-heap` | 993 | 78 children blocked on `thread_mutex_` held by the other heap's mutator (7.9%) | CR-015 with two mutators |
| `closing` | 1,148 | **14 of 40 trials** aborted in `assert(bg_ep_ == Finished)` | CR-005 |
| `closing-early` | 285 | **16 of 40 trials** aborted | CR-005's wider window |
| `relaunch` (trace build) | 11,653 | 46 launches inside prepare: **3 in the CR-004 window, 43 CR-023 stalls**; 16 trials CR-005 | CR-004, CR-023 |
| `det-cr015` | 1 per trial | 3/3 (and 2/2): child blocks on `thread_mutex_` | CR-015, deterministic |
| `det-cr003` | 1 per trial | 3/3 (and 2/2): `thread_mutex_` free, drain blocks on a stranded job | CR-003, deterministic |
| `det-cr005` | 1 per trial | 3/3 (and 2/2): the parent aborts | CR-005, deterministic |
| `det-cr004` | 1 per trial | 3/3 (and 2/2): a relaunch between the stop and the lock | CR-004, deterministic (harmless) |

Notes:
- **CR-003 never showed at random.** Its CAS window is always inside a post, which holds
  `thread_mutex_`, so a host child there blocks on `thread_mutex_` first (CR-015). Its
  drain-then-post window is a few instructions wide. `det-cr003` pauses the forker between
  `drain()` and `m_.lock()` (probe `m6.pool.drained`) while the mutator completes a post: the child
  then blocks in `drainHelperWork`, every time. This also shows the model's step-7 point at the
  code level: the as-built CAS window is masked by CR-015, so a `thread_mutex_` handler whose
  prepare runs first closes both.
- **CR-023 at the code level:** 43 of 11,653 random host forks, exactly classified (the fork's
  `stopAndJoin` stored its stop at launch count L, and a launch followed while it waited; the gang
  was not running at the end of prepare). Three of the 24 recorded host-fork gang traces are
  CR-023 instances too (`gangs,host,12,...`: `gang.stop` gen 2, the host's `gang.join` gen 3), and
  `TraceGangs` accepts them, as the model allows it.
- **New: tearing down a heap the child does not own is unsafe beyond CR-013.** 9 of 1,372
  `host-exit` children died by a signal: `~ThreadLocalHeap` walking the dead mutator's RootSet hash
  set, copied in mid-update (SIGSEGV), and one malloc abort in the same teardown. The harness's
  mutator adds and removes RootSet roots on every allocation, so the rate overstates production,
  but the cause is general: any mutator-owned container can be copied mid-update, and the host
  child's `exit()` destroys it. The step-7 guard (skip the teardown of heaps the forking thread
  does not own) covers it; CR-003/CR-015's fixes alone do not. Proposed for the register.
- **Validate builds only: the P1 census is not fork-safe.** Its process-wide mutex and tables
  have no atfork handler: with `ECO_P1_CENSUS` on (the validate default), 3 of 307 two-heap
  children blocked in `p1::recordPromoted`, and host-exit children hung in the census's atexit
  print or crashed in `p1::forget`. The harness turns the census off (`FORK_HARNESS_CENSUS=1` keeps
  it) so the arms measure the GC's protocols.

### Trace validation

Hooks (compiled out; in a trace build they log only while an M6 harness sets `gc::tla_m6`):
- `GCHelperPool.cpp`: `pool.cas`, `pool.enq`, `pool.take`, `pool.done`, `pool.wfast`, `pool.wchk`,
  `pool.reset` (the job state as `rmw`/`rd` on its versioned value; `m_` sections on the `m6` clock),
  `pool.drained`, `pool.plock`, `pool.parent`, `pool.child`; `gang.stop` (in `stopAndJoin`);
  `fork.mprep`, `fork.mparent`, `fork.mchild`, `fork.bgreg`, `fork.bglock`, `fork.bparent`,
  `fork.bchild`. Probes (pause points for the deterministic arms): `m6.post.cas`,
  `m6.pool.drained`, `m6.stopset`, `m6.bg.stopped`.
- `OldGenSpace.cpp`: probe `m6.closing` (in `closingFinish`, the episode still running).
- The gangs' own events (`gang.launch/start/exit/join/run/runEnd`) and M1's cycle events are reused.

**A cross-model fix during the work.** The probes first fired in every trace harness. M1's
`tiny_graph.cpp` logs a `marks` event for every probe callback, so M1's `TraceHeap` rows rejected
at the first `m6.*` probe. The probes are now gated on `gc::tla_m6` too. After the fix M1 18/18,
M2 20/20, M3 15/15, M4 12/12, M5 27/27 and M7 15/15 of their trace rows ran as expected.

Specs:
- `TracePool.tla` (M6a, TraceAnyOrder) on `test/gc-helper-tsan/pool_trace.cpp` (`gc-pool-trace`):
  the real pool, a poster under a `thread_mutex_` stand-in, no fork / host fork (parent log) /
  mutator fork (parent log, or the child's log with its own workers). Hidden: the Mutator's
  control steps, the wait's block and wake, the workers' loop steps, and a **spurious wake-up**
  (the model's `WR_Blocked` needs a notify; a real condition variable may wake without one).
- `TraceGangs.tla` (M6b, TraceAnyOrder) on `gc-fork-trace gangs ...`: one 5c cycle of the real
  allocator (legacy nursery, B = 1), no fork / host fork racing the pauses / mutator fork (parent
  or child log), both prepare orders, mark threads 1 and 2, members held until the closing or not.
  The marker loop is hidden (M2's contract), so the log's grey count does not matter.

Rows (`test/tla/traces.txt`): 7 + 8 accept rows, 6 + 6 negative controls. Full runs: **28/28 as
expected** three times, then one run with the hang below (22/28: its 6 rows share the hung log),
then **28/28 as expected** after the fix.
States: 2,300 to 28,000 per row; 25–50 s for all rows.

Findings while building the specs:
- `TraceGangs` rejected every log at first: `join()`'s lock-and-check step (`J_Lock`) logs nothing,
  and it was neither hidden nor matched. A trace-spec error, not a model error.
- The pool's job ids had to be strings (the model's "no job" is `"none"`).
- A host fork recorded by `gangs` can itself hit CR-005 (the stop still pending at the closing):
  one run aborted. The scenario now waits for the fork before the closing minor; `det-cr005`
  covers CR-005.
- That wait then hung one run (`gangs,host,1,4,2,bg_first,1`, the harness timed out): the fork's
  `stopAndJoin` was waiting out a relaunched episode (CR-023) whose member the test hold
  (`test_bg_hold_`) kept from ending, while the mutator waited for the fork. In production the
  relaunched episode ends on its own (a stall, CR-023's severity); any episode that waits for the
  mutator would make CR-023 a deadlock. The scenario now releases the hold before it waits
  (12 of 12 reruns completed, one of them a CR-023 instance).

### Canary lines for the new files (A9, later wave)

- `file`: `test/gc-heap-tsan/fork_harness.cpp`, `test/gc-helper-tsan/pool_trace.cpp`,
  `test/tla/M6-lifecycle/TracePool.tla`, `TraceGangs.tla` (with their `.cfg` and `.keep`).
- `region` (add to wave 1's list): the M6 hook block at the top of `GCHelperPool.cpp` (the
  `tla_m6` macros), and in `OldGenSpace.cpp` the `m6.closing` probe inside `closingFinish` (already
  inside the `closingFinish` region).

## 2026-09-29 — canary baseline (test/tla/README.md "The canary")

The canary (`test/tla/manifest.txt`, `tla-canary` in every build) was first pinned today: 39 pins
name this model (6 census, 3 file, 6 grep, 24 region); the list is in MAPPING.md's "Canary pins (A9)" block. This is the
baseline: the pinned code is the code this model was checked against today (after the trace hooks,
wave 3's fixes and the `TLA-REGION` markers landed). From now on, a pin that fires needs an entry
here quoting the new hash prefix before `check-tla-manifest.sh --update` accepts it.


## 2026-09-30 — canary re-audit: register reproductions (test/tla/README.md "The canary")

Pins fired: region TLH.destructor (e50c08c7f202), census Allocator.hpp (bedee6e4aa91), grep F.threadMutex (e1f93bebd039).

Change (plans/threaded-gc-register-repros-impl.md, register reproductions; snapshot of the
prior tree `snapshots/register-repros/pre-impl-2026-09-30.tgz`). Code-level guards were added for
the open register entries. The runtime changes are of three kinds only, and none adds, removes or
reorders an atomic step, a lock, a shared location or a memory order on a production path:
- **test accessors** (`AllocatorTestAccess`: `acquireOldGenBlock`, `releaseOldGenBlock`,
  `freeBlocks`, `threadMutexHeldElsewhere`, `adoptThreadHeap`; `OldGenSpaceTestAccess`:
  `sweepCompleteDeferred`, `promoMuHeld`, `cyclePressureFinishDue`). They forward to existing
  functions or read existing fields; unit tests and harnesses call them only. They fire the
  footprint greps `F.promoMu`, `F.threadMutex`, `F.pageWorkCalls`, `F.oldGenFreeBlocks`,
  `F.setThreadHeap`, `F.parPromoActive` and the `Allocator.hpp` census by name only.
- **trace-only probes** (`ECO_TLA_TRACE_ONLY`, compiled out of every other build):
  `m5.item.taken`, `m5.item.copied`, `m5.item.popped` (`TenureWork.hpp`, gated by the new
  `tla_probes`, default false), `m5.l3.claimed` (`NT.TenureParEnv`), `m6.tlh.dtor`
  (`TLH.destructor`), `m6.census.locked` (`P1Census.cpp`). `tlatrace::probe` emits no event;
  it only calls the harness's callback while recording, so no recorded trace changes.
- **a stats-only counter** in `OGS.lazySweep`'s tail completion (`sweep_tail_completions`,
  `sweep_tail_in_promotion`), inside the existing `#if ENABLE_GC_STATS` block in the same
  `promo_mu_` section as the existing `total_post_sweep_shrink_ns` write.
`test/gc-heap-tsan/promo_sweep.cpp` gained non-trace arms (`promoDetMain`, tail mode, exact arrays
every minor); its trace section (`promoTraceMain`, the M4 trace harness) is byte-identical.

Runs (2026-09-30, this tree): `run_traces.py` (every harness rebuilt): **135/135 as expected** in 83 s.

The destructor's probe fires only in the fork harness's `det-cr031` arm (gated by `tla_m6`), which also records no event. `adoptThreadHeap` is a test-only accessor used by the fork harness's `-minor` arms, which run outside the fork contract on purpose. The M6 trace rows (TraceGangs, TracePool) all give their expected verdicts on the rebuilt `gc-fork-trace`.

**Verdict: no model change needed.**

## 2026-09-30 — register-fixes Phase 2 (§4.1-§4.4): CR-014, CR-001 (race), CR-002, CR-028 fixed (test/tla/README.md "The canary", one audit for the batch)

Pins fired for M6: census `runtime/src/allocator/OldGenSpace.cpp` (**2afe7bc4cf4d**: new relaxed `atomic_ref<GCPhase>` accesses of `gc_phase_` in promotion). No gang, pool, fork or lifecycle step changes; the new lines are M4's.

**Verdict: no model change needed.**

## 2026-10-01 — register-fixes §6.2: CR-012 option F (a second live mutator is forbidden), CR-012(d) fixed (test/tla/README.md "The canary")

Pins fired: region `AL.acquireOldGenBlock` (**4f5f0b1d4dcd**), region `AL.releaseOldGenBlock` (**0fe08577fb84**), census `Allocator.cpp` (**88ca56595b84**), census `Allocator.hpp` (**1936ebd9fe0e**), grep `F.threadMutex` (**ac671f10dc1d**: the new `allowMultipleMutators` lock_guard).

Change (plans/threaded-gc-register-fixes.md §6.2, CR-012 option F; HEAP_007, HEAP_060, GC_DET_001
amended): (1) `initThread` aborts when another `ThreadLocalHeap` is live unless
`allowMultipleMutators(true)` (a new `thread_mutex_`-guarded flag, reset by `reset()`; opted in only by
`main.cpp --threads N>1` and the two-heap test harnesses). (2) `acquireOldGenRegion` goes through
`PageWork::onFreshBump` (and the commit observer) like `acquireOldGenBlock`'s bump, so a heap's
initial region commits only the part above the commit-ahead window (CR-012(d), fixed with sequential
mutators too). (3) Hardening (§6.2 step 6): `old_gen_in_use_bytes_` is a `std::atomic<size_t>`
written only under `thread_mutex_` by a relaxed load + relaxed store (`addOldGenInUse` /
`subOldGenInUse`), read relaxed by `getOldGenCommittedBytes` (the unlocked triggers): no RMW, no
ordering, same values; TSan `cr012:a` is now clean. `allowMultipleMutators` takes `thread_mutex_` as a
leaf (it calls nothing).

M6 models the lifecycle locks (registry, gangs, pool, `thread_mutex_` in the fork prepare). The new `thread_mutex_` holder (`allowMultipleMutators`) takes no other lock and is called only at setup; the in-use counter accesses stay inside the existing `thread_mutex_` sections; the `initThread` abort runs under `thread_mutex_` with nothing else held. No lock order changes. **Verdict: no model change needed.**

## 2026-10-01 — register-fixes §6.3: CR-007 fixed, no-wait acquire for a promotion holder with n > 1 (test/tla/README.md "The canary")

Pins fired: region `AL.acquireOldGenBlock` (**58fd49f66454**).

Change (plans/threaded-gc-register-fixes.md §6.3, CR-007; HEAP_058/HEAP_059 amended): a promotion
holder of a parallel promotion with n > 1 workers (`OldGenSpace::acquireWaitPolicy()` =
`AcquireWait::AvoidUnderPromo`, passed at `ensureBagPageAvailable`, `allocateFromBagPage` and
`allocateLargeBlock`) gets the no-wait policy in `Allocator::acquireOldGenBlock` (modes 1/2 with
decommit on): (1) the first fitting **Pending** extent (`PageWork::isPending`, job-blind; `onReuse`
cancels it, never waits), (2) else a fresh bump, (3) else -- the old-gen cap leaves no bump room --
today's first fit (may wait; counted). The first-fit body was factored into a `takeFreeAt` lambda
(no behaviour change for `Allowed`). New PageWork API: `isPending`, `decommitOn`, `noteNoWait` (the
counters `nowait_pending_reuse_bytes`, `nowait_fresh_bytes`, `nowait_fallback_waits` and the M7 trace
event `nw`), `noteNoWaitSkip` (`nowait_skipped_extents`). Validate builds: a no-wait Pending reuse
must not raise `reuse_waits`, and `releaseBlockToAllocator` / `releaseUnassignedBlockToAllocator` abort
while `acquireWaitPolicy() != Allowed`. No lock, atomic or memory order is added; every new
PageWork call runs under `thread_mutex_` like the old ones.

M6 sees `acquireOldGenBlock` only as a `thread_mutex_` holder that may wait on a pool job; the policy removes waits (outside the cap) and adds no lock. **Verdict: no model change needed.**


## 2026-10-01 — register-fixes Phase 5: the unified fork design (CR-003/004/005/013/015/023/031/032) (test/tla/README.md "The canary")

Pins fired: files `GCHelperPool.hpp` (**376411c19869**), `GCHelperPool.cpp` (**22f4e3f2b546**); new file and census pins `GCFork.cpp`; regions `OGS.launchBackground` (**011248915015**), `OGS.runCycleStepConcurrent` (**289cdccf4bd4**), `OGS.closingFinish` (**af1f59d07ebb**), `TLH.minorGC` (**896f924a1e35**), `NT.tenureLaunch` (**c844a0dfc358**), `NT.tenureConcLaunch` (**873a1bb7f7be**), `AL.onGCPauseEnd` (**21aae9bc0c5a**), `AL.destructor` (**4cd5c1af901a**); censuses `Allocator.cpp` (**98ff871fcd48**), `Allocator.hpp` (**12959cd0b43c**), `GCHelperPool.cpp` (**98e0cc199b0b**), `GCHelperPool.hpp` (**297cf886ba5a**), `NurserySpace.cpp` (**ac75856d10b4**), `P1Census.cpp` (**ce0924594df0**), new census pins `ThreadLocalHeap.{cpp,hpp}`; greps `F.bgEp` (**add33fc189d1**), `F.atfork` (**850ac4ab5ed2**), `F.threadMutex` (**6cdf9fdc0767**).

Change (plans/threaded-gc-register-fixes.md §7, Phase 5; HEAP_007 fork contract, HEAP_058, HEAP_065,
HEAP_070 amended, HEAP_075 new): (1) `GCFork.{hpp,cpp}`: ONE `pthread_atfork` registration with fixed
layers (gangs: registry -> each background gang's `m_` to set `fork_hold_` -> `stopAllForFork` -> each
gang's `m_` held -> `GCMarkGang` `run_m_` -> its `m_`; allocator: `thread_mutex_`; census: the P1 census
mutex and detector N's; pool: `GCHelperPool::m_`, drained and held); the three old registrations are
gone. (2) No teardown holds `thread_mutex_` while it takes a gang lock (`cleanupThread`,
`finishTenureForExit`, `reset`, `~Allocator`). (3) CR-003/015: `post`'s Idle->Posted CAS and the enqueue
in one `m_` section; the pool prepare drains and keeps `m_` in one section; the allocator layer locks
`thread_mutex_`, the child re-creates it and records `fork_child_` / `fork_owner_`. (4) CR-013/004:
`GCBackgroundGang::launch` returns false (refuses) while `fork_hold_`; `launchBackground` then leaves
`bg_ep_ = None` (`cm.episodes_refused`), `tenureLaunch` / `tenureConcLaunch` count `rs.fork_refusals`
and the join's orphan path finishes the job. (5) CR-023: `stopAndJoin` waits for
`generation_ != my_gen || finished_ >= members` and clears `running_` only for its own generation;
`launch` notifies `cv_done_`. (6) CR-005: `closingFinish` accepts `bg_ep_ == None`. (7) CR-031:
`~Allocator` (and `initThread`, `getCombinedStats`, `validatePageWork`) never touch a heap the forker
does not own in a forked child; validate builds check `ThreadLocalHeap::owner_` in `minorGC` /
`majorGC`. (8) CR-032: the census layer; `atexitReport` returns in a forked child. Trace-only: the
probe `m6.tm.held` in `onGCPauseEnd` (under `thread_mutex_`), `fork.bghold`, `gang.refuse`, the step
event's `refused` field and an M1 `stop` after a refused launch.

**Model first (before the code).**
- **HelperPool.tla (M6a).** The `FIX` constant is gone: the fixed handlers are the default
  (`DrainHoldsLock`, `PostUnderLock`, `TmFirst`), and `MUTANT` turns pieces off. Rows flipped to
  **pass**: `pool_host_fork_stranded` (9,464 states; ChildNoStranded, ChildLocksFree, PoolRunOnce,
  WaitSeesDone, ParentJobsFinish, MutatorProgress), `pool_host_fork_locks` (9,464), `pool_host_child_hang`
  (10,556; HostChildProgress). A6 mutants (the old fix rows): `pool_as_built_2026_09` violates
  ChildNoStranded (449), `pool_no_tm_cas_outside` ChildNoStranded (305), `pool_no_tm_drain_split`
  ChildNoStranded (575), `pool_no_tm` ChildLocksFree (231), `pool_no_tm_child_hang` HostChildProgress
  (5,508), `pool_tm_last` MutatorProgress (4,408); `pool_guard_after_tm` now runs with `no_tm` (the
  guard's design) and still violates HostChildProgress. The `no_start` mutant also gates the start in the
  merged post step. Rows `pool_host_fork_fix_*`, `_tm_first`, `_tm_last`, `pool_host_child_fix_*`,
  `pool_deep_tm_first_2workers` were deleted (identical to the flipped rows or now mutants); the host-fork
  deep rows also check ChildNoStranded / ChildLocksFree.
- **Gangs.tla (M6b).** New `hold` (fork_hold_), `G_Hold` after `G_Reg` (each gang's m_, the hold set
  BEFORE the stops), the refusal branch of `L_Lock` (CM: `bgEp := "None"`; TN: the job stays,
  `U_TFinish` finishes it), `SJ_Wait` waiting for `finished >= NM \/ gen # sgen` and clearing `running`
  only when `gen = sgen`, `ClosingFinished` accepting `None`, `FIX` removed; `ForeignStop` (a stop with
  no fork, no hold) and `RelaunchWaitsStopper` (the relaunched member ends only after the stopper
  returned; ghost `fstop`). `StopWaitsOwnEpisode` is now "same generation, or the stopper's wake-up is
  enabled". The prepare order is `bg_first` in the code (GCFork); `PrepareOrder = "mark_first"` stays as a
  variant the fix must also pass. Rows flipped to **pass**: `gangs_host_fork` (14,959), `_1cpu_closing`
  (9,018), `gangs_host_fork_window` (14,959; also ChildHeldTenure, ParentProgress),
  `gangs_two_gangs_window` (97,084), `gangs_host_fork_stall` (14,959), deep `gangs_deep_host_fork_mark_first`
  (11,784); `gangs_host_fork_fix_closing` deleted (now the default). New rows: `gangs_foreign_stop` pass
  (4,979; ParentProgress, StopWaitsOwnEpisode, LJ_*, ClosingFinished, HandoffClean), deep
  `gangs_deep_b2_foreign_stop` pass (31,935). New A6 mutants: `no_fork_hold` ChildHeldTenure (4,921),
  `hold_after_stop` ChildHeldTenure (4,243), `no_fork_hold_window` ChildHeldAny (1,135), `no_stop_gen`
  ParentProgress (4,979), `stop_gen_clears_running` LJ_RunningExact (973), `closing_asserts_finished`
  ClosingFinished (12,035).
- `run_models.py --model M6`: quick 48/48; deep 18/18 (`gangs_deep_wide_exit` 1,032,905 states, the largest).
- **Trace specs.** `TracePool`: `pool.cas` is the merged CAS-and-enqueue step (`M_PostCas`), `pool.enq` a
  check of its count at `M_PostDone`; `pool.drained` is `F_Drain` (m_ kept) and `pool.plock` a check;
  `pool_trace.cpp` registers a GCFork allocator layer for its `thread_mutex_` stand-in (F_Tm). The old
  negative control `drop:pool.enq:1` matched nothing any more (the event is a check now) and became
  `set:pool.enq:1:out=7` (reject). `TraceGangs`: `fork.bghold` = `G_Hold`, `gang.refuse` = `L_Lock`'s
  refusal, a `step` with `refused` checks `bgEp = None`, a stopAndJoin whose generation was relaunched
  returns with no `gang.join` (hidden `SJ_Wait`); `.keep` gains `fork.bghold`, `gang.refuse`; new
  negative control `drop:fork.bghold:1` (reject). The `gangs` harness writes `order = bg_first` (the
  order that runs) for both registration orders. `run_traces.py --model M6`: 29/29.

**Code**: as above. A6 negative controls in code (revert checks, `run_fork_arms.py --flavor trace`):
allocator layer off -> `det-cr015` hang_tm 3/3 (and `det-cr003` hang_tm: the forker took the pool's m_
while the mutator held thread_mutex_); pool fix and allocator layer off -> `det-cr003` hang_drain 3/3
(the pool fix alone is masked in code by the allocator layer, as `pool_host_fork_tm_first` predicted);
hold off -> `det-cr004` window 3/3, `det-cr013-*` reproduce; closing assert restored -> `det-cr005`
aborts 3/3; `~Allocator` drop off -> `det-cr031` 3/3 (and with the hold off too, `det-cr013-l3-exit`);
census layer off -> `det-cr032` 3/3; `stopAndJoin` generation-blind -> CRT `CR-023` stalls, clearing
running unconditionally -> CRT `CR-023` sees running() false. `det-cr015` now pauses at the new probe
`m6.tm.held` (thread_mutex_ only): its old pause point, post's CAS, is under the pool's m_ since the fix.

**Verdict: model updated (HelperPool, Gangs, TracePool, TraceGangs, MAPPING.md).**

## 2026-10-01 — frontend-heap-release P1: explicit release takes thread_mutex_ (test/tla/README.md "The canary")

Pins fired: census `Allocator.cpp` (**7d5d75af1902**: four new
`std::lock_guard<std::recursive_mutex> lock(thread_mutex_)` lines), grep `F.threadMutex` (**00cb061f21bd**,
the same four lines). New pin: region `AL.releaseDiscard` (M6, M7).

plans/frontend-heap-release.md P1 (§3, HEAP_076): the explicit release. New `ThreadLocalHeap::majorGCAndShrink` (TLA-REGION `TLH.majorGCAndShrink`): ONE pause and ONE sync point (an outermost `PauseEndHook` around a nested `majorGC(MajorReason::Explicit)`, then `OldGenSpace::finishSweepForRelease` (lazy sweep driven to Idle, `while (gc_phase_ != GCPhase::Idle)`, aborts if a cycle is active) and `shrinkToFloorForRelease` = `maybeShrinkCapacity(0, ShrinkPass::Forced)`). New `Allocator::collectMajorAndRelease` (after that pause, under `thread_mutex_` only: TLA-REGION `AL.releaseDiscard` = `page_work_->drainAll(decommitOn())` + counter reads; `malloc_trim` after the lock) and `Allocator::collectMinor` (two `thread_mutex_` snapshot sections around a plain `minorGC`). Both are fatal inside a pause (`pause_depth_ != 0`).

Re-audit. The four sections: `collectMajorAndRelease`'s snapshot (counter reads only) and its drain
(`AL.releaseDiscard`: `PageWork::drainAll(true)` waits for every pool job of the PageWork slots, then
discards the Pending extents inline), and `collectMinor`'s two snapshots. All run on the owning mutator
outside any pause (fatal otherwise), after the collection and shrink returned: no gang lock, `run_m_`,
`promo_mu_` or registry is held, and none is taken under `thread_mutex_` (HEAP_075's order: gangs →
`thread_mutex_` → census → pool `m_`). Under `thread_mutex_` the drain waits only on pool jobs, whose
workers take only the pool's `m_` (HEAP_058), exactly like `drainHelperWork` and the sync point's
`takeSlot` waits, so a fork's prepare that waits for `thread_mutex_` is bounded by the pool's progress (the
CR-015 shape, `pool_host_fork_*` rows). No new atomic, thread, job kind or fork-handler state.
**Verdict: no model change needed** (M7 models the drain step itself: `DiscardAllPending`).

## 2026-10-09 — plans/spawn-not-fork.md: Eco.Process spawns with posix_spawn, no runtime fork() left (test/tla/README.md "The canary")

Pin `F.fork` (grep) moved, new hash prefix `e3b0c44298fc`: the grep now matches nothing. The two
`fork()` calls in `eco-kernel/src/eco-kernel/Process.cpp` (`spawn`, `spawnProcess`) were replaced
by `Elm::platform::spawnChild` (posix_spawnp; SYS_007), so no runtime or kernel source calls `fork()`.
M6 models a fork as an action of an arbitrary thread (the host or an embedder), with HEAP_075's
prepare/parent/child layers and the child continuing on the forker's heap. That is unchanged and is still
exercised by the fork harness and the fork unit tests, which keep forking. `posix_spawn` runs no
pthread_atfork handler (pinned by test/platform/SpawnTest.cpp S1), so a spawn is not a fork in M6's
sense. No fork handler, lock, layer or lifecycle state changed.
**Verdict: no model change needed.**

## 2026-10-06 — eco-kernel/src/eco renamed to src/eco-kernel (test/tla/README.md "The canary")

Pin `F.fork` (grep) moved, new hash prefix `a6e632eaf3ea`. The kernel C++ directory was renamed so
it no longer collides with `src/Eco` on case-insensitive filesystems. The grep still finds the same
two `fork()` calls in Process.cpp with identical text; only the path prefix in the census lines
changed. No fork site, fork handler or lifecycle state changed.
**Verdict: no model change needed.**

## 2026-10-05 — Windows link: the paced assist's expected-work product without __int128 (test/tla/README.md "The canary")

Pin fired: region `OGS.runCycleStepConcurrent` (**d618e7fcb354**).

Change: the paced assist's `expected = cycle_predicted_ * num / H` (P§3.5, GC_DET_001) was computed
in `unsigned __int128`, whose divide lowers to `__udivti3`, which the MSVC runtime lacks (`ecoc.exe`
failed to link on Windows). It is now `q * num + (r * num) / H` with `q, r = predicted / H,
predicted % H`: exact, because `num <= H` keeps `q * num <= predicted`, and `T` is a `uint32_t`, so
`r * num < H * H < 2^62`. Checked against the `__int128` form on 20,000,075 cases, the edges included
(predicted = 2^64 - 1, H = 2^31): no mismatch. Same value on every platform, so the decision stays
deterministic. No atomic step, lock, shared location or memory order changed. M6 maps
`runCycleStepConcurrent` for `U_Reap` and `U_Relaunch` (`reapBackground`, the relaunch, `bg_ep_`), which
this edit does not touch.
**Verdict: no model change needed.**

## 2026-10-09 — plans/large-object-space.md: the large-object space, header-less bodies, O7 (test/tla/README.md "The canary")

Change (plans/large-object-space.md, HEAP_080/HEAP_081): every old-gen-direct large object (split String/Bytes bodies, YLOS, pinned pointer-free objects, the permanent fallback) now lives in LOS blocks: ordinary `alloc_buffer_size` blocks acquired like bag pages and materialized with `BlockInfo::los` (page index, mark arena, region bounds unchanged), whose free space a mutator-only `LargeObjectSpace` manages (1 KiB granules, a bitmap per block); larger objects keep is_large blocks. Every LOS object is tracked in `large_bodies_` (kind 0 body, 1 YLOS, 2 old: `promoteYoungLarge` and `promoteLargeHeader` re-kind to 2 instead of erasing); `losSweepAtMarkEnd` (inside `finalizeMetaAfterMark`) frees unmarked tracked LOS entries and sets LOS `live_bytes` to used granules; empty LOS blocks beyond `los_empty_keep` are released after the reclaim. LOS blocks are excluded from the flip, reclaim, shrink, evacuation and lazy sweep (`fully_swept` stays true). Bodies are header-less in raw blocks (`kLosRaw`): `greyObject` marks them without a push. O7: `takeFreeAt` releases a reused extent's tail.

Pins fired: regions `OGS.reset` (**08e1c6a83562**), `AL.acquireOldGenBlock` (**c06879029f66**); census `OldGenSpace.cpp` (**714b07d48107**).

`reset` re-initializes the mutator-only `LargeObjectSpace` (`los_.init`): no lock, thread or fork state. `acquireOldGenBlock`'s O7 tail release is an ordinary `releaseOldGenBlock` under the already-held recursive `thread_mutex_` (same lock, same layer, HEAP_075 unchanged). **Verdict: no model change needed.**

## 2026-10-29 — comments-only re-commenting pass over runtime/src (test/tla/README.md "The canary")

Pins fired: file `runtime/src/allocator/GCHelperPool.hpp` (**0a2658df8c77**); file `runtime/src/allocator/GCHelperPool.cpp` (**a55d63ce68aa**); file `runtime/src/allocator/GCFork.cpp` (**41c038ecc462**); file `runtime/src/allocator/TlaTrace.hpp` (**e351c414173c**).

Change: comments and whitespace only, from the C++ re-commenting pass. No atomic step, lock, shared location or memory order changed. Method: the snapshot `snapshots/pre-repro-fixes-2026-10-28.tgz` reproduces every one of these pins' recorded hashes, so it is the audited baseline. Each file was compared with it after stripping comments (`gcc -fpreprocessed -dD -E -P`) and collapsing whitespace: the code is identical. Grep pins that fired matched comment lines only. MAPPING.md cites the tree of 2026-09-28/29 by line number and names functions because lines drift; no function or variable named here was renamed. `tla-trace` was re-run after the change (see the entry's last line). **Verdict: no model change needed.**

`tla-trace` 2026-10-29: 141 rows as expected; **9 `M6:TraceGangs` baseline rows FAIL (reject)**. In each the model accepts `minor` and then rejects the mutator's `gang.stop` of a gang whose member is `eco-tenure0`: the harness (`test/gc-heap-tsan`, gc-fork-trace) now runs the region nursery's tenure gang, which `TraceGangs` does not model. This is harness/model drift from the region-everywhere default (2026-10-09), unseen because `tla-trace` could not build from 2026-10-28 to 2026-10-29 and was not run before that; it is not caused by this comments-only change. Open: either pin the gangs harness to the legacy nursery or model the tenure gang. The `TracePool` rows all pass.

## 2026-10-29 — Gangs: the 7c collector in every region minor, either registration order (TraceGangs on region-mode logs)

Finding: the 9 `M6:TraceGangs` baseline rows rejected (entry above). The gangs harness runs the region
nursery, so the log has the 7c tenure collector, which `TraceGangs.cfg` (`TwoGangs = FALSE`) did not
model. With `TwoGangs` on, two real mismatches between `Gangs.tla` and the code remained:

1. Every region minor starts with `tenureJoin` and ends with `tenureLaunch` (`ThreadLocalHeap::minorGC`:
   `tenureJoin` before the copy, `tenureLaunch` from a scope guard on every return path, after the
   cycle's step). The model did this only for the ordinary minors. It now also has: the job launched by
   the minor before the cycle (`U_Pre`) and the t0 pause's join of it (`U_T0Join`); the closing pause's
   launch (`U_CloseLaunch`); and the scheduled handoff's own pause, which runs at the next minor's
   `stepMarkCycle` (`HandoffDue`), with its join and launch (`U_HandoffJoin`, `U_HandoffLaunch`). The
   join is the procedure `TenureJoin` (`T_Join`, `T_Finish`), the old inline `U_Tenure`/`U_TFinish`.
   No fork is modelled between the closing and the handoff pause (the harness never forks there).
2. The registry order was fixed `[tn, cm]`. `bgRegistry()` is in construction order: the collector is
   built by the first `tenureLaunch`, at the END of a region minor, the 5c gang by the first concurrent
   t0, so when the first region minor also starts the cycle the 5c gang registers first. The gangs
   harness does exactly that (its warm-up forces a cycle at the first minor), and its forks stopped the
   5c gang before the collector. The order is now a variable `reg1`, either gang when `TwoGangs`,
   chosen at `Init` (`R1`, `R2` derived from it), so every two-gang configuration checks both orders.

`TraceGangs.tla`: `TwoGangs` comes from the log (a gang key that is neither `bgkey` nor `fgkey` is the
collector's); `eco-tenure*` threads map to `tb1` / `ctb1`; `gang.launch` / `gang.refuse` / `gang.stop` /
`gang.join` are matched for the gang they name; the first collector launch (before the log) is hidden,
and so may be its member's start and exit when they predate the log.

Results: `tla-check` M6 quick 48/48 and deep 18/18 as expected (every mutant still violates its
invariant; `two_gangs_window`, `deep_two_gangs`, `deep_two_gangs_mut`, `deep_1cpu_two_gangs` pass in
both registration orders); `tla-trace` M6 29/29 (every baseline accepted, every corruption rejected).
No code defect: the code's behaviour was correct, the model was incomplete. **Verdict: model updated.**

## 2026-11-04 — `F.atexit` / `F.atfork` / `F.fork` widened to eco/system (test/tla/README.md "The canary")

Pin fired: grep `F.atexit` (M6), new hash prefix **b5e7ee7962e3**. `F.atfork` and `F.fork` did not change (no
`pthread_atfork` or `fork(` call in `system-kernel/src`; eco/system starts children with `posix_spawn`).

Change: the canary row fix of M1's 2026-11-04 entry (`F.externalRoots`), applied to the three exit and fork
greps: `footprint-greps.txt` now also globs `system-kernel/src/*/*/*.cpp` and `*.hpp`. No code changed; the
grep now sees two existing, never-audited exit handlers:
- `Terminal/Terminal.cpp`: `std::atexit(&restoreAtExit)`, registered once by `setRaw(true)` the first time raw mode
  goes on. The handler makes one `tcsetattr(0, TCSADRAIN, ...)` while raw mode is on.
- `Tls/TlsContext.cpp`: `std::atexit(&tlsQuiesce)`, registered once by `ensureTlsInit`. The handler calls
  `IoReactor::quiesce(100)`: a release store of `quiesceRequested`, a wake, and a bounded wait on the reactor's own
  `qMu` / `qCv` for its acknowledgement.

Re-audit against M6b (`ExitGangs`, `X_Reg` ... `X_Done`):
- Ordering. Both are registered lazily on the eco thread, so either can be registered after the first gang's
  constructor registered `stopAllAtExit`, and then runs BEFORE it, while gang members may still be running. That is
  harmless because neither handler takes the registry mutex, a gang's `m_`, `run_m_`, the pool's `m_` or
  `thread_mutex_`, nor reads or writes any gang, pool or allocator state, nor touches the heap. They commute with
  every M6 step; `ExitSafe` is about the state `stopAllAtExit` leaves, which they do not touch.
- Blocking. `tlsQuiesce` waits at most 100 ms, then returns whatever the reactor did. The reactor thread has no heap,
  never touches it (IoReactor.hpp) and takes no GC lock, so it cannot be waiting for anything `exit()` holds, and
  the mutator calls `exit()` between pauses (no GC lock held). An in-flight reactor handler is not stopped, as
  before; it touches no state M6 or the heap models own. `restoreAtExit`'s `TCSADRAIN` can wait for tty output,
  which no GC thread produces.
- Heap-touching exit work (the exit major in `atexitPrintStats`, `finishTenureForExit`, `drainHelperWork`) is
  registered at startup (`installStatsHandlers`), before any of these, so it still runs after both and after
  `stopAllAtExit`, as MAPPING.md §3 states.
- Fork: neither handler is a fork handler, and eco/system adds no `pthread_atfork` or `fork`.

MAPPING.md §3 gains one abstraction row for these non-modelled exit handlers (the argument above). The spec is
unchanged, so `tla-check` was not needed. No code defect. **Verdict: no model change needed.**

## 2026-11-08 — OldGenSpace::reset clears the deferred-bytes sums (plans/large-body-deferral-pacing.md)

Pin fired: region `runtime/src/allocator/OldGenSpace.cpp` `OGS.reset` (**21305bf2e0ea**).

Change: beside the existing `deferred_frees_.clear()`, `reset` zeroes `deferred_summed_n_` and
`deferred_summed_bytes_`, the running sum behind `cycleDeferredBytes()` (HEAP_084, M1's AUDIT.md of the same
date). Two plain mutator-owned fields, written where the vector they summarise is emptied. `OldGenSpace::reset`
is not modelled (MAPPING.md §3: a test path, after the mutator's own `stopAndJoin`); nothing here adds a thread,
lock, atomic or fork interaction. **Verdict: no model change needed.**

## 2026-11-19 — constructor census promotion counter (test/tla/README.md "The canary")

Pins fired: grep `F.atexit` (**f453020be9cc**: the new `std::atexit(eco_ctor_census_dump)` in `RuntimeExports.cpp`).

Change (plans/constructor-representation-levels.md, unit M0, the constructor census): each nursery promotion path (the parallel minor's `copyClaimed`, the tenure gang's heap and parallel arms, the serial `NurserySpace` copy) now calls `ctorCensusPromoted(h)` inside its `ENABLE_GC_STATS` block, after the copy, beside the existing `copies.promotion` statistics call. With the census on (`ECO_CTOR_CENSUS_OUT` set) it does one relaxed `__atomic_fetch_add` on `eco_ctor_census_promoted[h.refcount]`, a statistics-only array no GC code reads; with it off, one predictable branch. `h` is the header of the object just copied, read by the worker that copied it. The census id lives in `Header.refcount` (15 bits), set by the mutator in `eco_ctor_census_mark` when it allocates the object, before the object is published; no model gives `refcount` a meaning, and the old generation uses it only on `Tag_Free` cells, which the hook skips (it counts `Tag_Custom` only). A static initializer registers `std::atexit(eco_ctor_census_dump)` when the variable is set: the handler reads the arrays and writes a file, takes no lock and touches no allocator state, and runs on the exiting mutator after every minor pause has joined its workers, so it cannot block a forked child or race a promotion.

No atomic step, lock, shared heap location or memory order of any modelled protocol is added, removed or reordered: the new RMW is on a location outside every model's state, relaxed and write-only during GC. **Verdict: no model change needed.**

## 2026-11-23 — value-hash String census dump (test/tla/README.md "The canary")

Pins fired: grep `F.atexit` (**4871e5146a7a**: the new `std::atexit(print)` in `runtime/src/allocator/ValueHash.cpp`).

Change (plans/seq-data-structures-performance.md D4, the String hash census): with `ECO_HASH_CENSUS=1`, the value
hash's String path counts each String it reads into plain counters and a per-minor-epoch address table, all owned by
the mutator (the hash runs only on the mutator; no GC thread calls it), and registers, lazily at the first counted
hash, `std::atexit(census::print)`. Like the stats and census dumps of MAPPING.md's "other `std::atexit` handlers"
row, it may therefore be registered after the first gang's constructor and run BEFORE `stopAllAtExit`, while members
may still run. The handler only reads those mutator-owned counters and writes to stderr: it takes no gang, registry,
pool or allocator lock, reads or writes no gang state and touches no heap object, and it runs on the exiting mutator,
which is the only writer of what it reads. So it commutes with every M6 step and cannot block one. Off (the default),
nothing is registered.

No atomic step, lock, shared heap location or memory order of any modelled protocol is added, removed or reordered.
MAPPING.md's row for the other `std::atexit` handlers now names the value-hash census dump. **Verdict: no model
change needed.**


## 2026-11-30 — String search rope census dump (test/tla/README.md "The canary")

`F.atexit` grep, new hash prefix 4dc2fee22d5f. `runtime/src/allocator/StringOps.cpp` gains the census of
plans/string-rope-search-in-place.md W1 (`ECO_STRING_SEARCH_CENSUS=1`): plain counters of the five String search
operations' calls and rope operands, written only by the mutator (the operations run only on the mutator; no GC
thread calls them), and registers, lazily at the first counted call, `std::atexit(search_census::print)`. Like the
value-hash census dump above, it may therefore be registered after the first gang's constructor and run BEFORE
`stopAllAtExit`, while members may still run. The handler only reads those mutator-owned counters and writes to
stderr: it takes no gang, registry, pool or allocator lock, reads or writes no gang state and touches no heap
object, and it runs on the exiting mutator, which is the only writer of what it reads. So it commutes with every M6
step and cannot block one. Off (the default), nothing is registered.

No atomic step, lock, shared heap location or memory order of any modelled protocol is added, removed or reordered.
MAPPING.md's row for the other `std::atexit` handlers now names the String search census dump too. **Verdict: no
model change needed.**

## 2026-12-08: native port values step 8 (collections inside host callbacks)

Change: a collection may now start inside a host callback on the eco thread, from a direct-builder call
(`AllowCollectScope`, HEAP_083/HEAP_096); `PauseEndHook`'s HEAP_083 abort is unchanged otherwise. The pause is an
ordinary eco-thread pause (gang start, helper pool, stop), started from a deeper frame; the helper threads, the
pool, fork handling and process exit see nothing different, and no lock is held by the callback's frames (the port
registry's mutexes are released before any callback). No atomic step, lock or lifecycle transition is added,
removed or reordered. **Verdict: no model change needed.** Canary green.

## 2026-12-08: the box census's exit handler (plans/primitive-boxing-elimination.md step 0) — grep F.atexit `4fdf7c22e25b`

Change: `RuntimeExports.cpp` registers `boxCensusExitDump` with `std::atexit`, from a static initializer and only when
`ECO_BOX_CENSUS_OUT` is set, so it runs after `stopAllAtExit` (registered later). It reads the census's counters and
stack map, which only the mutator writes (one mutator, HEAP_007; plain fields, no atomic or lock), and calls
`dladdr` (the loader's own lock), `__cxa_demangle` (malloc) and `fopen`. It takes no gang, pool or allocator lock and
touches no heap object. In embedding, `atexitStopEcoThread` (registered after it) joins the eco thread before it
runs. MAPPING.md's row of other `std::atexit` handlers names it. No atomic step, lock, shared location of a modelled
protocol or memory order changes. **Verdict: no model change needed.**


## 2026-12-16: kernel folders renamed (plans/jvm-source-layout-and-build.md step 1) — grep F.atexit `c661849373d7`

Change: `elm-kernel-cpp/`, `eco-kernel-cpp/` and `system-kernel-cpp/` are now `elm-kernel/`, `eco-kernel/` and
`system-kernel/`. The census lines of F.atexit are the same source lines in the same files; only the path prefix of
each line, and the folder names in footprint-greps.txt, changed. No source line, atomic step, lock, shared location
of a modelled protocol or memory order changes. **Verdict: no model change needed.**

## 2026-12-16: the GC statistics exit handler moves to ProgramStart.cpp (plans/eco-run-jit-02-program-start.md, audited with sub-plan 04) — grep F.atexit `cca060a46f94`

Change: sub-plan 02 moved `std::atexit(atexitPrintStats)` from `eco_entry.cpp` to
`installStatsHandlers` in `runtime/src/platform/ProgramStart.cpp`, which `eco::installExitStatistics()`
calls once, at the start of `main`, before the allocator, any gang or the program's thread exists, as
before. The handler is the same stats dump MAPPING.md's row of other `std::atexit` handlers names: it
reads only mutator-owned counters, takes no gang, registry, pool or allocator lock, and, registered
before every gang constructor, runs after `stopAllAtExit`. (02 landed without this entry; the canary
reported the pin when 04 ran it.) No atomic step, lock, shared location of a modelled protocol or
memory order changes. **Verdict: no model change needed.**

## 2026-12-17: eco-run's exit-report handler (plans/eco-run-jit-07-host-binary.md) — grep F.atexit `3311719c047d`

Change: the new `eco-run` host (`runtime/src/jit/EcoRunDriver.cpp`) registers `atExit` with `std::atexit` in
`runPreparedProgram`, right after `eco::installExitStatistics()` and before `eco::runProgram`, so before the
allocator, any gang or the program's thread exists. Registered before every gang constructor, it runs after
`stopAllAtExit` (and before the GC statistics handler). It calls the JIT engine's `finishForExit` (compile threads
only: they never touch the heap, a collector structure or a lock a collection takes, HEAP_102, HEAP_103) and, when
asked for, prints the lowering report (`LoweringStats`, its own mutex). It takes no gang, registry, pool or allocator
lock and touches no heap object, like the other handlers of MAPPING.md's row. No atomic step, lock, shared location
of a modelled protocol or memory order changes. **Verdict: no model change needed.**

## 2026-12-20: the tiering test hosts' exit checks and the signal storm's exit report (plans/eco-run-tiering-04-mutator-signals.md, plans/eco-run-tiering-06-tier-scheduler.md) — grep F.atexit `160838b203cc`

Pin fired in the end-of-series gates of the tiering series (steps 04 and 06 landed without this entry). Three
`std::atexit` registrations, all in test-only code, none in a shipped host:
- `runtime/src/platform/ProgramStart.cpp`: `std::atexit(stormReportAtExit)` (step 04; `ECO_SIGNAL_STORM_HOOK`
  builds, and only when `ECO_TEST_SIGNAL_STORM_HZ` asks for a storm). Registered once (`std::call_once`) by
  `SignalStormScope::arm` on the program's thread, AFTER `Allocator::initialize`. The handler makes one atomic
  exchange of `g_stormReportOwed` and, when a report is owed, `open`/`read`/`write`/`close` and
  `pthread_sigmask`/`sigtimedwait` with a zero timeout (`writeStormReport`): no wait.
- `runtime/src/codegen/ecoc.cpp`: a lambda (step 06; `ECO_RUN_TIER_TESTING` builds, JIT mode), registered on the
  main thread after `loadProgram` and before `eco::runProgram`, so before the allocator exists. It calls
  `tierTestCheck` (a copy of the process-wide `TierTestSnapshot` under `gSnapshotMutex`, EcoTiering.cpp, a leaf
  mutex held only for that copy and for `setTierTestSnapshot` in `finishForExit`; optionally one `fopen`/`fprintf`
  of the swap log), prints one line and, when the check failed, calls `std::_Exit(125)`.
- `runtime/src/jit/EcoTierTesting.h`: `installTierExitChecker`'s lambda (step 06; the same builds:
  `eco-run-tiertest`, `EcoRunner`, `ecoc`), registered before the program is loaded. It reads the relaxed atomic
  `gTierWorkInFlight` and calls `std::_Exit(125)` when tier work is in flight. The grep did not see this one: its
  globs named `*.cpp` and `*.hpp` only, and `runtime/src/jit` and `runtime/src/codegen` use `.h`. Canary row fix:
  `F.atexit`, `F.atfork` and `F.fork` in `footprint-greps.txt` now also glob `runtime/src/*/*.h` (45 files).
  `F.atfork` and `F.fork` did not change (no `pthread_atfork` or `fork(` in those headers).

Re-audit against M6b (`ExitGangs`, `X_Reg` ... `X_Done`), as for the eco/system handlers of 2026-11-04:
- Ordering. The storm's handler is registered after the allocator is initialised, so it can come after the first
  gang's constructor registered `stopAllAtExit` and then runs BEFORE it, while gang members may still run. The two
  tier handlers are registered before the allocator exists and run after `stopAllAtExit`. Either order is harmless:
  none of the three takes the registry mutex, a gang's `m_` or `run_m_`, the pool's `m_`, `thread_mutex_` or any
  allocator lock, reads or writes gang, pool or allocator state, or touches a heap object. They commute with every
  M6 step; `ExitSafe` is about the state `stopAllAtExit` leaves, which they do not touch.
- `std::_Exit(125)` from a handler. It ends the process at once (`exit_group`): no later handler, no static
  destructor, no `~Allocator`, `~OldGenSpace` or `tenureTeardown` runs, and every thread ends with the process, as
  for `abort`, a fatal signal, and eco-run's own `exitHostFailure` (EcoRunDriver.cpp). M6's exit obligation is about what
  runs AFTER `stopAllAtExit` in an `exit()` that continues; after `_Exit` nothing runs, so it holds vacuously
  whether `stopAllAtExit` had run or not. No GC thread is waited for and none can be left waiting on the mutator
  by it.
- Blocking. No handler waits for a thread. `gSnapshotMutex` is a leaf taken only for one copy of the snapshot, by
  the thread that runs the engine's `finishForExit` and by the handler; never by a GC thread, and never while a GC
  lock is held (`exit()` is called between pauses).
- The storm's sender thread keeps signalling the mutator while `exit()` runs handlers. That is step 04's hook as it
  was before the handler was added (SYS_013): the sender takes no lock and touches no modelled state, and the
  handler of signal 61 only counts.
- Fork: none is a fork handler; the runtime and the kernels have no `fork(` call (`F.fork` is empty). In a child of
  a host or test `fork` that calls `exit()`, the storm handler writes a line (no lock), the checker reads one
  atomic. `ecoc`, the one host whose handler takes `gSnapshotMutex`, is never forked.
- Heap-touching exit work (the exit major, `finishTenureForExit`, `drainHelperWork`) is still registered at startup
  by `installStatsHandlers` where a host installs it, and runs after `stopAllAtExit`, as MAPPING.md §3 states.

Choices considered: removing the registrations. Not done: `ecoc` and `EcoRunner` install no other exit handler the
check could ride on (only `eco-run` has `atExit`), and the storm's report must also be written in hosts that never
call `installExitStatistics` and for a program that calls `exit`, which no scope destructor sees.

MAPPING.md's row of other `std::atexit` handlers now names the three. No atomic step, lock, shared location of a
modelled protocol or memory order changes; no model was re-run. **Verdict: no model change needed.**

## 2026-12-24: comments rewritten — census Allocator.hpp `0fbe5d0215e1`

Change: only comments in `runtime/src/allocator/Allocator.hpp` changed; with comments removed, the file is
identical to the version pinned before, checked by script. The census had counted two lines of an old block
comment that mention a mutex; that comment has been rewritten. No atomic step, lock, shared location or
memory order is added, removed or reordered. **Verdict: no model change needed.**
