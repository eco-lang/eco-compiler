---
status: partial
updated: 2026-12-19
remaining: "Held gates, on the user's go: `full`, Gate B2 with leg (d) of `run-signal-storm` (`--with-eco-run-e2e`, never run), the static musl Docker check (T1 and T7 there), Mac and Windows builds (the API must compile). Hardening of M21 and M27 is step 05's. The two `close`-retry defects stay with the eco/system series."
---

# `eco run` tiering 04: a reserved signal on the mutator, and the `EINTR` audit

Step 04 of the series indexed in `plans/eco-run-tiering.md` (the index; it wins on every name,
constant and rule of its Part 3 until this plan's "Index issues" are taken into it). It is the
prerequisite of hot detection by sampling (D1 (a), D8 (a)): before step 05 sends a signal to the
mutator thousands of times a second, every blocking call the mutator can reach must survive it.

"Verified" means read in the code on 2026-12-18. Anything not checked is marked **UNVERIFIED**.

---

## Goal

1. Pick the sampler's signal, `kTierSampleSignal` (D8 (a)): one real-time signal, the same number
   under glibc and static musl.
2. Add the process-wide reservation API of index 3.1, `eco_signal_reserve` / `eco_signal_reserved`,
   and make `SignalService::subscribe` refuse a reserved signal (a declared difference, SYS_003).
3. Audit every blocking call **the mutator can reach** (index row 04) for `EINTR` and for short
   transfers, classify each site, fix the unsafe ones with tests that fail first, and show the rest
   safe.
4. A stress leg that signals the mutator at 10 kHz, with the sampler's handler flags, while the E2E
   I/O programs run; it must stay green.

### Non-goals

- The sampler itself, its timer, ring, monitor, `--tier` and `hot.csv` (step 05). No signal is sent
  in any shipped path by this step; only a test hook (compiled out of release builds) sends one.
- Calls only other threads make. The timer of step 05 is thread-directed (`SIGEV_THREAD_ID`), so
  only the mutator receives the signal (Design 2). Sites on other threads are listed for
  completeness and left alone, except where a defect was found in passing ("Found on the way").
- macOS and Windows: the API compiles there and reserves nothing (`ENOSYS`); tiering is off there
  (index Non-goals).
- Any change under `runtime/src/allocator/` (index Non-goals). The allocator sites the mutator
  reaches are shown safe below without a change.
- Tiering stays off by default; tier-0 and AOT objects are byte-identical (this step changes no
  codegen).

---

## Depends on / provides

**Depends on:** 01's decision record with D1 = sampling (the index's recommendation). Nothing of
02-03; this step may be built in parallel with them (disjoint code: `runtime/src/platform`, the
kernels, their tests, plus two run-only lines in `runtime/src/jit/EcoRunCacheEnv.def`, Step 7).
**If D1 = counters, this step is dropped** (index row 04).

**Provides** (exact names; 05 uses them):

| name | what | where |
|---|---|---|
| `eco::platform::kSampleSignal` | `61` (= `SIGRTMAX - 3` on Linux x86-64 glibc and musl, checked at run time by `eco_signal_reserve`) | `runtime/src/platform/SignalReserve.hpp` (new; see Index issues 1, 2) |
| `eco::jit::kTierSampleSignal` | `= eco::platform::kSampleSignal`; added to `EcoTiering.h` by 05 (index 3.1, ruled 2026-12-18), not by this step | `runtime/src/jit/EcoTiering.h` |
| `extern "C" int eco_signal_reserve(int signo)` | 0, or an errno value: `EINVAL` (not in `[SIGRTMIN, SIGRTMAX]` of this libc), `EBUSY` (a handler other than `SIG_DFL`/`SIG_IGN` is installed: someone already owns it), `ENOSYS` (no real-time signals: macOS, Windows). Idempotent: a second call for a reserved signal returns 0. Permanent. Call before main | `SignalReserve.{hpp,cpp}`; `PlatformRuntime.hpp` includes `SignalReserve.hpp` |
| `extern "C" int eco_signal_reserved(int signo)` | 1 if reserved, else 0; one acquire load; async-signal-safe | same |
| `eco::platform::addReservedSignals(sigset_t &set)` | adds every reserved signal to `set` | same |
| `eco::platform::ignoreReservedSignalsForExec(struct ReservedExecState &saved)` / `restoreReservedSignalsAfterFailedExec(const ReservedExecState &)` | sets every reserved signal to `SIG_IGN` (which discards its pending instances) before an `exec`, and puts the old actions back when the exec failed | same |
| `eco::platform::kSampleSignalFlags` | `SA_SIGINFO \| SA_RESTART \| SA_ONSTACK`: the flags 05's handler and 04's storm handler are installed with (SYS_013) | same |
| `ECO_TEST_SIGNAL_STORM_HZ=<n>` (test hook, `ECO_TEST_HOOKS` builds only) | `runProgram` signals the mutator with `kSampleSignal` n times a second from main's start to its return; `ECO_TEST_SIGNAL_STORM_REPORT=<dir>` makes each process append `<pid> sent=<s> handled=<h>\n` to `<dir>/storm.txt` | `runtime/src/platform/ProgramStart.cpp` |
| SYS_013 `MutatorSignalSafety` (new), SYS_003 amended | | `design_docs/invariants.csv` |

---

## Current state (verified 2026-12-18)

### Signals today

- **`SignalService`** (`system-kernel/src/eco-system/Core/SignalService.{hpp,cpp}`) installs one
  handler per subscribed signal with `SA_RESTART` and an empty mask (`SignalService.cpp:215-219`);
  `subscribe` accepts any number in `1..127` below `NSIG` except `SIGKILL`/`SIGSTOP`
  (`:200-208`). It already delivers signals to whichever thread the kernel picks, the mutator
  included, so the mutator's blocking calls are exposed to `SA_RESTART` signals today.
- **What Elm can subscribe:** only `SIGINT` and `SIGTERM` (`System/SystemManager.cpp:150-165`)
  and `SIGWINCH` (`Terminal/TerminalManager.cpp:146`; `Terminal/Terminal.cpp:197-198` adds
  `SIGINT`/`SIGTERM` listeners in raw mode). No kernel lets an Elm program choose a number, so
  refusing a real-time signal changes nothing an Elm program can observe; the refusal concerns
  C++ callers (embedders, tests) only. (D8's "a guest may subscribe any signal below 128" is
  true of the C++ API, not of Elm: Index issue 4.)
- **Other handlers:** the GC-statistics handlers (no `SA_RESTART`, `ProgramStart.cpp:153-170`;
  fatal signals plus `SIGINT`/`SIGTERM`/`SIGQUIT`, statistics builds only); the crash reporter
  (`SA_SIGINFO | SA_ONSTACK`, `JitCrashReport.cpp:296-314`), whose write loop handles `EINTR`
  and short writes (`:166-176`) and whose sleep loops on `EINTR` (`:357-360`).
- **No real-time signal is used anywhere** in `runtime/src`, the kernels or `test/` (grep for
  `SIGRT`, verified).
- **Spawn** resets `SIGPIPE`, `SIGINT`, `SIGTERM`, `SIGWINCH` to default in every child and
  empties its mask (`runtime/src/platform/Spawn.cpp:658-672`).
- **The one production `exec`** (SYS_010), `eco::platform::replaceProcess`
  (`runtime/src/platform/EcoRunLaunch.hpp:321-336`), empties the calling thread's mask, sets
  `SIGPIPE` to default and calls `execv`, on the mutator (it is reached from the kernel
  `Eco.Kernel.NativeDriver.runJit`, `eco-kernel/src/eco-kernel/NativeDriver.cpp:148-180`).
- **Where the reservation API could live:** `system-kernel` already includes
  `platform/PlatformRuntime.hpp` and `platform/Scheduler.hpp` (`Core/Core.hpp:35-36`), so a call
  from `SignalService` into the runtime is allowed (SYS_001 is about Elm values only). But
  `Spawn.cpp`, which must call `addReservedSignals`, is compiled **standalone** into binaries that
  link no runtime library: `eco-run-cache-test` (`runtime/src/jit/EcoRun.cmake:115-117`),
  `mlir-equivalence` and the runner at `test/CMakeLists.txt:426-431, 480` ("compiled into the
  runners that link no runtime library"). `PlatformRuntime.cpp` is in the three runtime source
  lists (`runtime/src/codegen/CMakeLists.txt:377, 499, 623`) beside `Spawn.cpp` (`:375, 497,
  621`) and `ProgramStart.cpp` (`:379, 501, 625`). Hence a small new file (Design 3).
- **Test hooks:** `runtime/src/platform/TestHooks.hpp` defines `ECO_TEST_HOOKS` = 1 without
  `NDEBUG` (the `dev` and `build` presets, the test binaries) and 0 in release; precedent for an
  environment-armed hook: `ECO_IOR_FAIL_INIT_FOR_TEST` (`Core/IoReactor.cpp:509`).
- **Every program starts through `eco::runProgram`** (HEAP_104; `ProgramStart.cpp:264-302`,
  `runOnThisThread`): native executables, embedded programs, `eco-run`, `EcoRunner`,
  `ecoc -emit=jit`. The mutator is the thread that runs `runOnThisThread` (a 64 MiB thread by
  default, `:362-377`).
- **Cache environment:** every `ECO_*` name not classified run-only is keyed
  (JITC_001); `ECO_E2E_*`, `ECO_RUN_*`, `ECO_GC_*` are run-only prefixes
  (`runtime/src/jit/EcoRunCacheEnv.def:28-34`). `ProgramStart.cpp` is in no archive that
  `check-run-cache-env.py` scans (`EcoRun.cmake:97-105` lists EcoPasses, EcoDialect,
  EcoNativeDriverStatic, EcoProgramLoader, EcoRunDriver, EcoRunCache).

### The audit: blocking calls the mutator can reach

Method: every call in `runtime/src`, `elm-kernel/src`, `system-kernel/src`, `eco-kernel/src`,
`elm-explorations-kernel/src`, `experimental-kernel/src` of `poll`, `ppoll`, `epoll_wait`,
`select`, `nanosleep`, `clock_nanosleep`, `usleep`, `sleep`, `sleep_for`, `sigtimedwait`,
`sigwaitinfo`, `pause`, `sem_*wait`, `wait*`, `accept*`, `connect`, `recv*`, `send*`, `read*`,
`write*`, `pread`/`pwrite`, `fsync`, `flock`, `fcntl(F_SETLKW)`, `open*`, `getaddrinfo`,
`tcsetattr`, `ioctl`, stdio output, `condition_variable` and `atomic::wait`, `posix_spawn`,
`exec*` (grep, then each hit read in place). The thread each site runs on was read from the
file's own header and the call path. The kernels' design rule is that the eco thread (the
mutator) does no blocking system call: `SysWorkPool.hpp:3-5` ("the eco thread, which runs all
Elm code, must not wait on them"), `IoReactor.hpp:3-15`, `HttpService.hpp:1-3`,
`WaitService.hpp:1-6`. The audit confirms it, with the exceptions below.

**Classes.** **S-loop**: the call retries on `EINTR` and continues after a short transfer.
**S-lib**: a library call that never fails with `EINTR` by contract, or loops itself.
**S-file**: a regular file (reads and writes of regular files are not interrupted by signals on
Linux's local file systems). **S-benign**: an interrupted call only shortens a wait its caller
repeats anyway. **S-off**: not on the mutator (the thread-directed sample never reaches it).
**FIX**: unsafe, fixed in this step. **CHECK**: safe by reading library sources that are not in
this container; pinned by a test of this step.

| # | site (file:line) | call | thread | class | note |
|---|---|---|---|---|---|
| M1 | `runtime/src/platform/Scheduler.cpp:767, 773` | `condition_variable::wait_for` (10 s) / `wait` with predicate | mutator (the idle event loop) | S-lib | `pthread_cond_*wait` never returns `EINTR` (POSIX); the predicate loop absorbs a spurious wake. glibc/libstdc++ and musl/libc++ alike |
| M2 | `runtime/src/jit/EcoUnitScheduler.cpp:504, 564, 683` | `stateCv_.wait(pred)` | mutator in a demand pause (`eco_jit_resolve`) | S-lib | as M1. The resolver's frame and the stubs are signal-safe: the kernel skips the 128-byte red zone, the handler of 05 touches neither the heap nor the stack walk |
| M3 | `runtime/src/allocator/GCHelperPool.cpp:289, 306, 318, 494, 712, 740`; `RuntimeExports.cpp:3296` | `condition_variable::wait`, `atomic::wait` | mutator in a collection, or at exit | S-lib | futex waits looped by the library (libstdc++ and libc++ `atomic::wait`: **CHECK**, pinned by T7) |
| M4 | `runtime/src/allocator/MarkWork.hpp:490-497` (`sleepMicros`, called at `:510` backoff, `:658` test jitter); `OldGenSpace.cpp:4464` (test hold); `TenureWork.hpp:631`; `MinorWork.hpp:191`; `GCHelperPool.cpp:155` | `nanosleep(&ts, nullptr)`, `sleep_for` | mutator when it marks or tenures with the helpers | S-benign / S-lib | `sleepMicros` returns early on a signal; every caller is an idle back-off or a test delay inside a loop that rechecks its condition. `sleep_for` loops on `EINTR` in libstdc++ and libc++ (**CHECK**, T7). No allocator change |
| M5 | `system-kernel/src/eco-system/Core/SignalService.cpp:132-147` (`takeFromPipe`), `:149-177` (`takePending`) | `read` of the non-blocking self-pipe; `sigtimedwait` with a zero timeout | mutator (`pollReady`, from the scheduler's readiness check) | S-loop | both retry `EINTR`; `takePending` only takes **subscribed** signals, so never the reserved one (Step 3 makes that a rule) |
| M6 | `system-kernel/src/eco-system/Terminal/Terminal.cpp:139, 149` | `tcsetattr(TCSADRAIN)` | mutator (`setStdInRawMode`) | S-loop | retried on `EINTR` |
| M7 | `Terminal.cpp:162` | `tcsetattr(TCSANOW)` (restore at exit) | mutator / exit thread | S-loop-free | `TCSANOW` does not wait for the output to drain; not interruptible in practice; a failure only leaves raw mode at exit. Accepted (no change) |
| M8 | `Terminal.cpp:283-291` (`setTitle`) | `write(1, ...)` loop | mutator | S-loop | retries `EINTR`, advances by the short count |
| M9 | `Terminal.cpp:52`, `:179, 248, 266, 283` | `ioctl(TIOCGWINSZ)`, `isatty` | mutator | S-lib | never block |
| M10 | `system-kernel/src/eco-system/ChildProcess/ChildProcess.cpp:459, 559` | `write` of one byte to the collector's wake pipe | mutator | S-loop | `EINTR` loop; one byte is never short |
| M11 | `ChildProcess.cpp:554`, `ChildProcessManager.cpp:174` | `waitpid(pid, 0)` after `SIGKILL` | mutator (`abandonJob`, a failed spawn) | S-loop | `EINTR` loop |
| M12 | `ChildProcess.cpp:693`, `ChildProcessManager.cpp:139` → `runtime/src/platform/Spawn.cpp:685-686` | `posix_spawn(p)` | mutator | S-lib | the parent waits killably for the child's `exec` (`CLONE_VFORK`), with all signals blocked by glibc and musl around the clone (**CHECK**); a CPU timer and pending signals are not inherited by a child. T5 spawns under the storm |
| M13 | `runtime/src/platform/WaitService.cpp:113-117` (`tryPopReady`) | `waitpid(WNOHANG)` | mutator | S-loop | never blocks; `EINTR` loop |
| M14 | `runtime/src/platform/Spawn.cpp:720-722, 735-737` (`pollChild`, `waitChild`) | `wait4` | callers' threads; `waitChild` only from the Windows launcher (`EcoRunLaunch.hpp:281-287`) and harnesses | S-loop | both retry `EINTR` |
| M15 | `runtime/src/platform/EcoRunLaunch.hpp:321-336` (`replaceProcess`) | `execv` | mutator (`NativeDriver.runJit` when `eco run` itself runs under `eco-run`) | **FIX** (F1) | an instance of the sample signal generated after the last user-mode instruction (a CPU-timer expiry during the `execve` system call) stays pending across `exec` (pending signals are preserved) while the handler is reset to `SIG_DFL`, whose action for a real-time signal is to terminate: the new `eco-run` would die before its first instruction. Whether a deleted timer's pending signal survives depends on the kernel version (**UNVERIFIED**; the container runs 6.12). Fixed by `SIG_IGN` before `exec` (Design 5) |
| M16 | `runtime/src/platform/Spawn.cpp:658-667` | `POSIX_SPAWN_SETSIGDEF` set | mutator and others | **FIX** (F2) | a reserved signal the process ignores (after F1's `exec`, `eco-run` starts with it ignored) would stay ignored in every child; F2 adds the reserved signals to the reset set |
| M17 | `eco-kernel/src/eco-kernel/NativeDriver.cpp:3-4, 78, 112` → `runtime/src/codegen/EcoNativeDriver.cpp:532, 697, 1385, 1477` (`eco-boot.cpp:386` uses the same call but is a build tool, not a mutator site) | in-process MLIR/LLVM lowering, then `llvm::sys::ExecuteAndWait(..., secondsToWait = 0)` (clang, the linker) | mutator ("The bodies run the whole lowering (and link) on the thread stepping the Task") | **CHECK** | LLVM's `Wait` retries `wait4` on `EINTR` when it waits for termination (no timeout) as far as known; this tree ships no LLVM source and the pin is LLVM 24 (**UNVERIFIED**). LLVM's file I/O uses `sys::RetryAfterSignal`; its thread pools wait on condition variables. Pinned by T6 (`ExecuteAndWait` of a 300 ms child under the storm) |
| M18 | `elm-kernel/src/core/DebugExports.cpp:50`, `elm-kernel/src/json/JsonExports.cpp:2644`, `eco-kernel/src/eco-kernel/Crash.cpp:28`, `elm-explorations-kernel/src/test/TestExports.cpp:39`, `system-kernel/src/eco-system/System/System.cpp:299`, the GC statistics' `print` | stdio to `stderr`/`stdout` (unbuffered: `initProgramProcess`) | mutator | S-lib | with `SA_RESTART`, a `write` interrupted before any byte restarts; one interrupted after a partial transfer returns the short count, and glibc's `_IO_new_file_write` and musl's `__stdio_write` loop until done (**CHECK**, pinned by T7's 1 MiB pipe write with a slow reader). Without `SA_RESTART` they would set the error flag and lose output: hence SYS_013's flag rule |
| M19 | `runtime/src/platform/ProgramStart.cpp:60-80` (`printGCStatsOnce`) | one `write` of at most 128 bytes, then stdio | the thread that exits or takes a fatal signal | S-lib | at most `PIPE_BUF`: atomic on a pipe; diagnostics only |
| M20 | `elm-kernel/src/time/TimeExports.cpp:180-200` | `readlink`, `fopen`/`fgets` of `/etc/timezone` | mutator (`Time.here`) | S-file | |
| M21 | `runtime/src/jit/EcoRunDriver.cpp:245-256` (ready file), `EcoLazyEngine.cpp:177-189` (unit log `writeAll`), `EcoLazyEngine.cpp:1274-1280` (`markMainStarted` writes the `main` row) | `fopen`/`fputs`, `write` loop | mutator before main; the unit log on the mutator at `markMainStarted` and on the exiting thread | S-file | the ready file is written before the sampler starts. `writeAll` stops at the first `-1`, so an `EINTR` would drop the rest of a row; only possible if `ECO_RUN_UNIT_LOG` names a FIFO or a slow file system. Hardened by 05 (which edits `UnitLog` for `hot.csv`), not here: index row 04 keeps this step out of `runtime/src/jit` |
| M22 | `runtime/src/jit/JitCrashReport.cpp:166-176, 357-360` | `write` loop, `nanosleep` loop | any thread in a fatal-signal handler | S-loop | 05 adds the sample signal to the reporter's `sa_mask` (05 Design) |
| M23 | `eco-kernel/src/eco-kernel/MVar.cpp:188-240` | none: a waiting `take`/`read` parks its Task (`parkResume`) | mutator | none | no blocking call |
| M24 | `elm-kernel/src/http/*`, `runtime/src/platform/TimerService.cpp`, `elm-kernel/src/time/TimeEffectManager.cpp`, `elm-kernel/src/core/Process*.cpp` | hand work to the HTTP worker or the timer thread | mutator only submits | none | |
| M25 | `elm-explorations-kernel/src/*` (markdown, webgl, linear-algebra, benchmark, test), `experimental-kernel/src/*` (Tensor, Dynamic, JsonAuto) | pure computation (the grep hits are method names `read`/`write`/`accept`) | mutator | none | `runtime/src/max` (libmax via `dlopen`) is used only by `spikes/` and `test/max`, reachable from no shipped kernel |
| M26 | `runtime/src/allocator/RuntimeExports.cpp:106-112` (`output_text`), `:3358-3366` (`Debug.log` value) | `fputs`/`fwrite` to `stderr`, or a `std::ostream` (test hosts' `tl_output_stream`) | mutator (`Debug.log`, `Debug.todo` text) | S-lib | stdio retries `EINTR` internally as M18 (glibc and musl); the test hosts' stream writes to memory. Pinned with M18 by T5 |
| M27 | `runtime/src/jit/EcoRunCache.cpp:450-470` (the cache report line) | one `write` of the line, `SIGXFSZ` blocked, `sigtimedwait` with a **zero** timeout | mutator (the report runs on the thread that loads or exits) | **FIX** (05 owns the hardening with M21) | one `write` with no `EINTR` retry and no short-write loop: under the sample signal the report line can be lost or cut. Give it M21's one-line `EINTR`/short-write loop. The zero-timeout `sigtimedwait` never blocks |
| M28 | `runtime/src/codegen/LoweringStats.cpp:48-52` (`[timeline]` lines) | one `write(2, ...)` | any lowering thread, the mutator when it lowers in-process (M17) | S-benign | diagnostics only (`ECO_TIMELINE`); a lost line on `EINTR` changes no output and no status. Accepted (no change) |
| M29 | `system-kernel/src/eco-system/Core/IoReactor.cpp:343-347` (`IoReactor::Impl::wake`) | `write` of 8 bytes to the eventfd | **the mutator** (every submit to the reactor) and the reactor | S-loop | `EINTR` loop; an 8-byte eventfd write is never short (`EAGAIN` = already woken) |

**Not on the mutator (S-off), for the record.** `SysWorkPool` workers: `FileSystem/FileSystemOps.cpp`
(every `open` retries `EINTR`, `:176, 311, 360, 518, 629, 672`; write loops `:150-156`), `Socket.cpp:99`
and `HttpServerService.cpp:241` (`getaddrinfo`). The reactor thread: `IoReactor.cpp:345-359`
(`epoll_wait` `EINTR` = next iteration; its `wake` also runs on the mutator, M29), `Socket/Conn.cpp:87, 102, 273, 812`, `Socket/Udp.cpp:129,
163`, `Core/SocketUtil.cpp:131-137`, `Tls/TlsTransport.cpp:290, 316` (OpenSSL works on memory BIOs;
the transport does the socket calls and loops on `EINTR`). Channel threads: `Core/FdChannel.cpp`
(`:680, 729-731` loops; `:837` `poll`/`select` `EINTR` = retry). Collector threads:
`ChildProcess.cpp:196-212`. `WatchService.cpp:184, 372`. The signal reader thread
`SignalService.cpp:58-74`. The `WaitService` waiters (`WaitService.cpp:79-81`). The timer thread
(`TimerService.cpp:87, 93`). **libcurl** runs on `HttpService`'s worker
(`runtime/src/platform/HttpService.cpp:36, 301`, with `CURLOPT_NOSIGNAL` at `:246`) and on
`HttpStream`'s per-transfer threads (`system-kernel/src/eco-system/HttpStream/HttpTransfer.cpp:756`,
`CURLOPT_NOSIGNAL` at `:533`): never on the mutator, so the sample never reaches it (index row 04
asked which thread: answered). **OpenSSL** runs on the reactor thread (`Socket/Conn.hpp:48-49,
82-86`; `TlsTransport.cpp:454, 490`); `SSL_CTX` setup reads only regular files
(`Tls/TlsContext.cpp:74-113`). Compile threads, the cache writer (blocks every signal, JITC_003),
GC helper and marker threads.

**Found on the way (not mutator-reachable; reported, not fixed here):**

- `system-kernel/src/eco-system/Core/SocketUtil.cpp:94-98` (`closeQuietly`) and
  `HttpServer/HttpServerService.cpp:30-35` (`closeFd`) retry `close` on `EINTR`. On Linux `close`
  frees the descriptor even when it reports `EINTR`, so a retry can close a descriptor another
  thread has just been given. They run on the reactor and pool threads. A one-line fix each (never
  retry `close`), for a follow-up in the eco/system series.
- SYS_007 names `eco-kernel/src/eco-kernel/Process.cpp`, which no longer exists, and says every
  child goes through `spawnChild`, while `EcoNativeDriver.cpp` starts clang and the linker with
  `llvm::sys::ExecuteAndWait`. For the invariant's owner.

**Summary.** Two sites need a fix (M15, M16), two need hardening that belongs to 05 (M21, M27),
and four library behaviours are pinned by tests (M3/M4 `sleep_for` and `atomic::wait`, M12
`posix_spawn`, M17 `ExecuteAndWait`, M18/M26 stdio). Timed waits do run on the mutator (M1's
10 s `wait_for`, M4's `sleepMicros` back-off), but each is a back-off or predicate loop that
re-checks its condition, so an early return is harmless. No `poll`, `select`, `epoll_wait`,
`sigtimedwait` with a non-zero timeout, socket call with `SO_RCVTIMEO`/`SO_SNDTIMEO`, or `connect`
runs on the mutator.

---

## Design

### 1. Which signal: 61

`kSampleSignal = 61`, that is `SIGRTMAX - 3` on Linux x86-64 under both libcs, checked at run time.

- **Not the bottom of the range.** glibc keeps the first real-time numbers for itself (NPTL's
  cancellation and `setxid` signals, 32 and 33; `SIGRTMIN` is 34 at run time) and musl keeps 32-34
  (`SIGRTMIN` 35) (both from memory of the libc sources, **UNVERIFIED** here; the run-time check
  covers them). Programs and libraries that want a private signal mostly pick `SIGRTMIN + n` with
  small n, and glibc's `SIGEV_THREAD` timers use an internal one there.
- **Not the very top.** Valgrind takes the highest signal number for itself and gives the client a
  lower `SIGRTMAX` (**UNVERIFIED**); 64 and 63 are also the usual picks of programs counting from
  the top.
- **A fixed number, not `SIGRTMIN + k`.** `SIGRTMIN` differs between the two libcs (34 and 35), so a
  relative choice would give two numbers to document and to test. 61 is inside both ranges.
- `eco_signal_reserve(61)` checks `SIGRTMIN <= 61 <= SIGRTMAX` (both are function calls in glibc
  and musl, so the check is at run time) and fails with `EINVAL` otherwise; 05 then turns tiering
  off with reason `timer`.

Rejected: `SIGPROF` (D8 (b)): a guest's profiler (gprof, `setitimer(ITIMER_PROF)`) would collide;
`SIGUSR1/2`: commonly used by embedders and tools.

### 2. Why only the mutator, and why `SA_RESTART`

The sampler of 05 arms a per-thread CPU timer with `SIGEV_THREAD_ID` naming the mutator: the
kernel queues each expiry on that thread only, never on another. A process-directed instance
(`kill(pid, 61)` from outside) can land on any thread that does not block it; 05's handler ignores
any instance whose `si_code` is not `SI_TIMER` or whose `si_value` is not the run's token, and
other threads see exactly what any `SignalService` signal does to them today. 05's tier threads
and monitor block every asynchronous signal (index 3.3 rule 9).

Because the timer counts the mutator's **CPU** time, it expires only while the mutator runs, never
while it sleeps in a blocking call; an expiry at the tick just before the mutator enters a call is
the only way one arrives during it. So the exposure is small, but not zero, which is why the audit
covers every blocking call.

SYS_013 fixes the handler flags: `SA_SIGINFO` (05 needs `si_overrun` and the context), `SA_RESTART`
(every restartable call restarts; the non-restartable ones are absent from the mutator, audit
summary), `SA_ONSTACK` (the handler runs on the thread's alternate stack when one is set, as
`eco-run`'s crash reporter sets for the program thread, `EcoRunDriver.cpp:214-219`, so a sample near
the end of the mutator stack does not turn into a different crash). The storm of this step installs
its handler with the same flags (`kSampleSignalFlags`), so the stress leg tests what 05 ships.

### 3. The reservation API: a file of its own

`runtime/src/platform/SignalReserve.{hpp,cpp}`, no dependency beyond libc, added to every source
list that compiles `Spawn.cpp` (Current state). `PlatformRuntime.hpp` includes `SignalReserve.hpp`,
so the index's location still declares the API. Reason: `Spawn.cpp` calls `addReservedSignals` and
is compiled into binaries without `PlatformRuntime.cpp` (Index issue 1).

- State: `std::atomic<uint64_t> gReserved[2]` (bits for signals 1..127), never reset.
  `eco_signal_reserve` sets a bit with `fetch_or(release)` after its checks;
  `eco_signal_reserved` is one `load(acquire)` and a mask (async-signal-safe, lock-free:
  `static_assert(std::atomic<uint64_t>::is_always_lock_free)`).
- `EBUSY` when `sigaction(signo, nullptr, &cur)` shows a handler that is neither `SIG_DFL` nor
  `SIG_IGN`: something (a `SignalService` subscription, an embedder) owns the signal. The runtime
  cannot see `SignalService` (layering), and does not need to.
- No unreserve. Tests that reserve run in spawned child scenarios (the existing `ChildScenario.hpp`
  and `test/eco-system-core` child scenarios).
- Windows: both functions exist, `reserve` returns `ENOSYS`, `reserved` 0. Platforms without
  `SIGRTMIN` (macOS): the same.

Rejected: putting the state in `PlatformRuntime.cpp` (breaks the standalone `Spawn.cpp` builds);
a weak symbol in `Spawn.cpp` (fragile under static musl linking).

### 4. `SignalService` refuses a reserved signal

`SignalService::subscribe` returns false for a reserved `signo`, before anything else changes
(after the embed-mode check), so `addListener` returns 0 and nothing is installed. `unsubscribe`,
`chainToPrevious` and `takePending` need no change: a reserved signal can never be subscribed, so
`counts_` is 0 for it and `takePending` never dequeues it (`SignalService.cpp:159-164`). The header
comment of `subscribe` (`SignalService.hpp:56-60`) names the new case. No Elm-visible change
(Current state).

### 5. `exec` and spawn

- **F1 (`replaceProcess`, Linux path):** before `execv`, `ignoreReservedSignalsForExec` sets every
  reserved signal to `SIG_IGN`. Setting a signal to `SIG_IGN` discards its pending instances, and an
  ignored, unblocked signal generated later (the timer is still armed until the kernel deletes it
  inside `execve`) is discarded at generation; the mask is emptied as today (SYS_010), so the
  reserved signal is not blocked (a blocked signal is queued even when ignored, so the order
  "ignore, then empty the mask" is not enough on its own: the mask must not block it at `execve`,
  which emptying ensures). On a failed `exec` the old actions are restored with the mask. The
  exec'd `eco-run` starts with 61 ignored; 05's sampler installs its handler with `sigaction` when
  tiering is on, and F2 keeps the ignored state out of its children. The macOS path
  (`POSIX_SPAWN_SETEXEC`) reserves nothing (no real-time signals) and is unchanged.
- **F2 (`Spawn.cpp`):** `addReservedSignals(defaults)` beside `SIGPIPE`, `SIGINT`, `SIGTERM`,
  `SIGWINCH`, so no child inherits an ignored reserved signal.

Rejected: blocking the signal across `exec` (the mask is inherited, so `eco-run` would start with
the sample signal blocked and a stale instance pending; SYS_010 empties the mask on purpose);
stopping the sampler from `replaceProcess` (the runtime does not know the sampler; a stop hook
would be a new cross-layer API for one call site).

### 6. The storm (test hook) and the stress leg

In `ProgramStart.cpp`, under `#if ECO_TEST_HOOKS`: when `ECO_TEST_SIGNAL_STORM_HZ` holds a whole
number from 1 to 100000, `runOnThisThread` (on the mutator, right after `alloc.initThread()`)
reserves `kSampleSignal`, installs a counting handler with `kSampleSignalFlags` if the disposition
is `SIG_DFL`, or keeps it if the installed handler is already the storm's own (an in-process host
such as `EcoRunner` or `ecoc` runs many programs in one process, and every run must be stormed);
any other handler (05's sampler, in a forced tier leg) makes the storm print nothing and do
nothing for that run, and the report line says `skipped`. It records the mutator's tid
(`syscall(SYS_gettid)`), and starts a sender thread that blocks every asynchronous signal and calls
`tgkill(getpid(), tid, kSampleSignal)` every `1e9 / hz` ns on an absolute `clock_nanosleep`
schedule (`TIMER_ABSTIME`, `EINTR` ignored). The storm stops (flag, join) on every path of
`runOnThisThread` before `alloc.cleanupThread()`, so it never signals a thread that has ended (a
reused tid). A guest that calls `exit` ends the process with the storm running, which is wanted:
the exit path's stdio runs under it. With `ECO_TEST_SIGNAL_STORM_REPORT=<dir>` the stop (or an
`atexit` handler, for `exit`) appends one line `<pid> <program> sent=<s> handled=<h>\n` (or
`<pid> <program> skipped\n`) to `<dir>/storm.txt` with one `O_APPEND` write, one line per run (not
per process); `<program>` is the program path or test name `runProgram` was given. The handler
counts per run (the counter is reset at arm time). Nothing is printed on stdout or stderr, so outputs and
`CHECK` directives are unchanged.

Covers every host at once (HEAP_104: all start through `runProgram`). Why `tgkill` from a thread,
not a CPU timer: it is deterministic in rate, reaches the mutator also while it sleeps in a call
(the worst case, which a CPU timer rarely produces), and needs none of 05's code.

`ECO_TEST_SIGNAL_STORM_HZ` and `ECO_TEST_SIGNAL_STORM_REPORT` are classified run-only in
`runtime/src/jit/EcoRunCacheEnv.def` (`ECO_RUN_CACHE_ENV_RUN_ONLY`), so a storm run does not
change `eco-run`'s engine key (JITC_001).

Rejected: an `LD_PRELOAD` shim (no tid of the mutator, no static musl); a separate test copy of
`eco-run` (a second LLVM link per build for one hook).

---

## Implementation steps

Each step: tests first, seen failing (where the step fixes something), then the change, then the
step's check. Scratch and logs under `/tmp/ecorun/tier/04/`. Test programs are built with
`--optimize` (plus `--debug` where they use `Debug.*`).

1. **Library pins (T7) first.** Add `test/platform/EintrAuditTest.{hpp,cpp}` to the `test` target
   (`test/CMakeLists.txt` platform list, `:263-273`): a fixture that installs a counting handler for
   a real-time signal with `SA_SIGINFO | SA_RESTART | SA_ONSTACK` and runs a sender thread at
   10 kHz against the calling thread (each case in a child scenario, so dispositions never leak).
   Cases: `std::this_thread::sleep_for(50 ms)` lasts at least 50 ms; `condition_variable::wait_for`
   with a predicate that becomes true after 50 ms returns true once; `std::atomic<int>::wait`
   returns only after the store; `fwrite` of 1 MiB to a pipe whose reader thread reads 4 KiB every
   millisecond delivers every byte, in order, and `ferror` stays 0; `posix_spawn` of `/bin/true`
   and `waitpid` of it succeed 200 times. Expected to pass at once (they pin S-lib rows M1-M4, M12,
   M18); a failure is a finding that adds a FIX row. Check: the cases pass under the `build`
   preset (glibc); the static musl run is part of the Docker check on the user's go.
2. **`SignalReserve.{hpp,cpp}` with its tests (T1).** Tests first in
   `test/platform/SignalReserveTest.cpp` (child scenarios): reserve 61 → 0; reserved(61) = 1,
   reserved(60) = 0; reserve again → 0; reserve `SIGUSR1` (not a real-time signal) →
   `EINVAL`; reserve `SIGRTMAX + 1` → `EINVAL`; install a handler on 62, reserve 62 → `EBUSY`;
   `SIG_IGN` on 63, reserve 63 → 0; `addReservedSignals` adds exactly the reserved ones;
   `ignoreReservedSignalsForExec` discards a pending, blocked instance (raise while blocked, call it,
   `sigpending` no longer holds 61) and `restoreReservedSignalsAfterFailedExec` brings back the old
   handler. Then write the files; add `SignalReserve.cpp` to the three runtime source lists
   (`runtime/src/codegen/CMakeLists.txt` beside `Spawn.cpp` at `:375, 497, 621`), to
   `eco-run-cache-test` (`EcoRun.cmake:115-117`) and to every `test/CMakeLists.txt` target that
   compiles `Spawn.cpp` (`:426-431`, `:480`); include it from `PlatformRuntime.hpp`. Check: T1
   passes; `cmake --build build` builds every target that compiles `Spawn.cpp`.
3. **`SignalService` refusal (T2).** Test first in `test/eco-system-core/SignalTest.cpp`, a child
   scenario "signal/reserved-refused": reserve 61, then `subscribe(61)` is false,
   `subscribers(61)` = 0, `addListener(61, ...)` = 0, the disposition of 61 is still `SIG_DFL`, and
   `subscribe(SIGUSR1)` still works. Fails before the change (subscribe returns true). Change
   `SignalService::subscribe` (`SignalService.cpp:200-203`) and the header comment
   (`SignalService.hpp:56-60`). Check: `eco-system-core-test` passes.
4. **F2, spawn resets reserved signals (T3).** Test first in `test/platform/SpawnTest.cpp`, child
   scenario: reserve 61, set it to `SIG_IGN`, `spawnChild` of `/bin/sh -c 'grep ^SigIgn:
   /proc/self/status'`; parse the hex mask; bit 60 (signal 61) must be clear. Fails before the
   change. Add `eco::platform::addReservedSignals(defaults)` at `Spawn.cpp:658-667`. Check: T3 and
   the existing `SpawnTest` cases pass.
5. **F1, `exec` discards the reserved signal (T4).** Test first in
   `test/platform/EcoRunLaunchTest.cpp`, child scenario: reserve 61, install a handler, call
   `replaceProcess` with `/bin/sh -c 'grep -E "^(SigIgn|SigPnd|ShdPnd):" /proc/self/status >
   <tmpfile>'`; the parent of the scenario reads the file: `SigIgn` has bit 60 set, `SigPnd` and
   `ShdPnd` do not. Fails before the change (61 is reset to `SIG_DFL` by `exec`, not ignored). Then
   change `EcoRunLaunch.hpp:321-336`: `ignoreReservedSignalsForExec` after the mask is emptied and
   before `execv`; `restoreReservedSignalsAfterFailedExec` on the failure path beside the `SIGPIPE`
   restore. Check: T4 and the existing `EcoRunLaunchTest` cases pass. Record, as evidence and not
   as a gate, a loop of 1,000 `replaceProcess` calls into a helper that exits 0, each under a
   10 kHz storm aimed at the exec'ing thread, before and after the change: the count of helpers
   killed by signal 61 (`/tmp/ecorun/tier/04/exec-race.txt`; 0 after; before, 0 is possible and
   does not refute F1, see M15).
6. **`ExecuteAndWait` pin (T6).** In `test/platform/EintrAuditTest.cpp` (the `test` target links
   LLVMSupport): `llvm::sys::ExecuteAndWait("/bin/sh", {"sh", "-c", "sleep 0.3"}, std::nullopt, {},
   0, 0, &err)` under the 10 kHz storm returns 0 and `err` is empty, 20 times. Expected to pass
   (M17 CHECK); a failure adds a FIX row: wrap the four calls of `EcoNativeDriver.cpp` and the one of
   `eco-boot.cpp` in a retry or move them to `spawnChild` (SYS_007), decided then.
7. **The storm hook (T8).** Test first in `test/platform/ProgramStartTest.cpp` (it runs
   `runProgram` with test hooks): with `ECO_TEST_SIGNAL_STORM_HZ=2000` and
   `ECO_TEST_SIGNAL_STORM_REPORT=<tmp>` set in a child scenario, a program whose `callMain` hook
   sleeps 100 ms via `std::this_thread::sleep_for` and then writes 64 KiB to a pipe returns
   normally, `storm.txt` has one line with `handled` > 100 and `sent` >= `handled`, and the hook
   leaves 61 reserved. A second `runProgram` in the same process (the in-process hosts' case)
   appends a second line, also with `handled` > 100: this fails against a hook that arms only on
   `SIG_DFL`. With the variable unset nothing is installed (`SIG_DFL`) and no file is
   written. Then implement Design 6 in `ProgramStart.cpp`; add the two names to
   `EcoRunCacheEnv.def` as `ECO_RUN_CACHE_ENV_RUN_ONLY`. Check: T8 passes; `check-run-cache-env`
   passes.
8. **The stress leg (Gates).** Add `test/scripts/run-signal-storm.sh <build> <outdir>`: it sets
   `ECO_TEST_SIGNAL_STORM_HZ=10000` and `ECO_TEST_SIGNAL_STORM_REPORT=<outdir>`, runs (a)
   `build/test/test --filter eco-system`, (b) `--filter elm-http`, `--filter elm-time`,
   `--filter elm-kernel-time` (the filter patterns match test names; **UNVERIFIED** that these
   strings select exactly those families: the script prints the count per filter and fails on 0),
   (c) `run-eco-run-tests` with the storm in its environment, and, only on the user's go together
   with Gate B2, (d) `run-jit-run-e2e` filtered to the eco/system programs
   (`TEST_FILTER=eco-system/ ECO_RUN_E2E_ENGINE=eco-run`, about 320 programs; index Part 9), each
   once into a file, then checks
   that every program run has its own `storm.txt` line with `handled` > 0: the script lists the
   programs each leg ran (from the suite's own output) and matches them to the `<program>` field,
   failing on a program with no line, with a `skipped` line, or with `handled` = 0 (a count of
   lines alone cannot tell an in-process host's first program from its others; the spawned
   children inherit the environment: **UNVERIFIED**, this check proves it), and that the suites
   passed. A
   failure here is a finding: reproduce it alone, add a failing test, fix, re-run the leg once.
   Add the CMake target `run-signal-storm` (not in `ALL`, not in `full`, beside the other
   `run-*` targets in the top-level `CMakeLists.txt`).
9. **Invariants and docs** (section below).
10. **Legs** (Gates), once each.

---

## Tests

| id | where | what | fails first? |
|---|---|---|---|
| T1 | `test/platform/SignalReserveTest.cpp` | the reservation API (Step 2) | new API |
| T2 | `test/eco-system-core/SignalTest.cpp` "signal/reserved-refused" | `SignalService` refuses a reserved signal | yes |
| T3 | `test/platform/SpawnTest.cpp` | a spawned child never inherits an ignored reserved signal | yes |
| T4 | `test/platform/EcoRunLaunchTest.cpp` | `exec` leaves the reserved signal ignored and not pending | yes |
| T5 | covered by T7's `posix_spawn` case and the stress leg's ChildProcess programs | spawn under signals | pin |
| T6 | `test/platform/EintrAuditTest.cpp` | `llvm::sys::ExecuteAndWait` under the storm | pin |
| T7 | `test/platform/EintrAuditTest.cpp` | `sleep_for`, condvar, `atomic::wait`, stdio partial writes, `posix_spawn` under the storm | pin |
| T8 | `test/platform/ProgramStartTest.cpp` | the storm hook | new hook |
| leg | `run-signal-storm` | the E2E I/O programs under 10 kHz | must be green |

---

## Acceptance criteria

1. `kSampleSignal` = 61; `eco_signal_reserve(61)` returns 0 in the glibc `build` preset (and in
   the static musl Docker check on the user's go).
2. T1-T4, T6-T8 pass; T2, T3, T4 were seen failing before their fixes (recorded in the step's log).
3. The audit table above is complete for the six folders and the two libraries: every row is
   S-*, FIX (fixed) or CHECK (pinned by a passing test). Any row added by a stress-leg finding is
   fixed with a test that failed first.
4. `run-signal-storm` green: every suite passes and every program's `storm.txt` line has
   `handled` > 0.
5. Default behaviour unchanged: nothing sends a signal unless `ECO_TEST_SIGNAL_STORM_HZ` is set in
   a test-hooks build; no reservation happens in any shipped path (05 adds the first); tier-0 and
   AOT objects hash-identical to the step's start.
6. No file under `runtime/src/allocator/` changed.

---

## Invariants and documentation

**New row** (six fields, no `;` inside a field), after SYS_012:

```
SYS_013;Runtime;MutatorSignalSafety;enforced;THE MUTATOR TOLERATES THE SAMPLE SIGNAL (plans/eco-run-tiering-04-mutator-signals.md). A process reserves a real-time signal with eco_signal_reserve (runtime/src/platform/SignalReserve) before main and never releases it: eco::platform::kSampleSignal = 61 (SIGRTMAX - 3 on Linux x86-64 under glibc and musl) for the tiering sampler (SYS_014). SignalService::subscribe refuses a reserved signal (SYS_003). A handler of a reserved signal is installed with SA_SIGINFO and SA_RESTART and SA_ONSTACK and is async-signal-safe. The sample signal is thread-directed to the mutator only (SIGEV_THREAD_ID). Every blocking call the mutator can reach in runtime/src and the kernels restarts or retries on EINTR and continues after a short read or write: every timed wait on the mutator (the allocator's sleepMicros back-off and the idle loop's wait_for) is a loop that re-checks its condition so an early return is harmless, and no poll or select or epoll_wait or socket call with a timeout or connect runs on the mutator (eco/system hands such calls to its pool and reactor and channel threads and libcurl runs on HTTP worker threads). replaceProcess sets every reserved signal to SIG_IGN before exec (discarding an instance generated during execve) and spawnChild resets every reserved signal to its default in the child. Children started by llvm::sys::ExecuteAndWait (clang and the linker of eco make) are not covered and may start with a reserved signal ignored, which is harmless to them. The audit table of the plan lists each site and its class and test/scripts/run-signal-storm.sh runs the E2E I/O programs with the mutator signalled at 10 kHz (ECO_TEST_SIGNAL_STORM_HZ test hook in ECO_TEST_HOOKS builds only).;runtime/src/platform/SignalReserve.cpp, system-kernel/src/eco-system/Core/SignalService.cpp, runtime/src/platform/EcoRunLaunch.hpp, runtime/src/platform/Spawn.cpp, test/scripts/run-signal-storm.sh
```

**SYS_003 amended** (eight fields kept; text appended to the seventh field, which ends "only a
channel's own thread closes its fd", with no new `;`):

> ... and only a channel's own thread closes its fd. SignalService::subscribe refuses a signal
> reserved with eco_signal_reserve (SYS_013), so no listener and no handler of this service is
> ever installed for it

**Docs.** `SignalService.hpp` (the `subscribe` comment); `SignalReserve.hpp` (file comment: why 61,
who reserves, the exec rule); `TestHooks.hpp` (lists the storm hook beside the others). User docs
change in 05, which makes `eco-run` reserve the signal (`docs/eco-run.md`, the declared
difference). No change to `design_docs/theory/` (no representation or codegen change).

---

## Gates

Once each, output to a file under `/tmp/ecorun/tier/04/`, read from there:

- the new tests: `build/test/test --filter <T1,T3,T4,T6,T7,T8 names>`, `eco-system-core-test`;
- `check-run-cache-env`;
- the engine legs: `build/test/test` (JIT E2E), `build/test/stress-test`, one tiny-nursery
  `stress-test` run; `run-eco-run-tests`; the `test/jit` unit tests (in `build/test/test`);
- AOT objects hash-identical to the step's start (the index's check);
- `run-signal-storm` (Step 8) and the eco/system E2E programs inside it.

On the user's go only: `full`, Gate B2, the static musl Docker check (T1 and T7 there), Mac and
Windows builds (the API must compile; nothing runs). The step lands `partial` with `remaining`
naming them if the targeted legs are green and those are owed.

---

## Risks and fallbacks

| risk | shows as | what to do |
|---|---|---|
| a blocking call on the mutator not found by the grep (a library called on the mutator) | a storm-leg failure | reproduce, add a test, fix; if the call is in a third-party library that cannot be fixed, 05 turns sampling off while the mutator is inside it is **not** possible cheaply: then D1 (b) for the affected platform, or document the program family as unsupported with tiering |
| 61 used by something in a user's environment (a preloaded library, an embedder) | `eco_signal_reserve` returns `EBUSY` | 05 turns tiering off with reason `timer` and says so under `--verbose`; nothing else changes |
| glibc or musl `SIGRTMIN`/`SIGRTMAX` differ from the assumed values | `EINVAL` from the reservation | the same fallback; T1 records the values |
| the storm leg is flaky on a loaded machine (10 kHz `tgkill` from one thread) | sent ≫ handled, timeouts | the leg checks correctness, not rates; `handled` > 0 is the only rate rule; run on an idle machine |
| `ExecuteAndWait` returns early on `EINTR` in LLVM 24 | T6 fails | FIX row: retry or `spawnChild` (Step 6) |
| children of the test binary do not inherit the environment | no `storm.txt` lines | pass the variables explicitly in the child's environment in `SpawnedChildren.hpp` (test code) |

---

## Contract changes

None beyond index 3.1 (the reservation API in `SignalReserve.{hpp,cpp}`, `kSampleSignal`,
`kSampleSignalFlags`, `run-signal-storm`, `ECO_TEST_SIGNAL_STORM_HZ` / `_REPORT`) and 3.7 (SYS_013,
SYS_003).

## Open questions for the master

Ruled in the index, 2026-12-18 (Part 9):

1. **Filtered `run-jit-run-e2e`:** not part of Gate B2's definition; it is leg (d) of
   `run-signal-storm` for the `eco-run` engine, run together with Gate B2 on the user's go.
2. **Reserve 61 always:** yes in `eco-run`, tiering on or off (05 does it in `runTool`); test hosts
   reserve it only when tiering is on.
3. **The two `close`-retry defects:** not fixed in this series. They run on the reactor and pool
   threads, which the thread-directed sampler signal never reaches, so tiering does not expose
   them; they stay in "Found on the way" for the eco/system series.

---

## Index issues

1. Location of the reservation API: resolved in the index, 2026-12-18 (`SignalReserve.{hpp,cpp}`).
2. Owner and home of `kTierSampleSignal`: resolved in the index, 2026-12-18 (alias added by 05).
3. The never-restarted list: resolved in the index, 2026-12-18.
4. D8's reason: resolved in the index, 2026-12-18.
5. Scope (`EcoRunCacheEnv.def`, top-level CMake): resolved in the index, 2026-12-18.
6. libcurl also in `HttpTransfer.cpp`: resolved in the index, 2026-12-18.

---

## UNVERIFIED items (summary)

- glibc's and musl's `SIGRTMIN` values and reserved numbers; Valgrind's use of the top signal
  (Design 1; the run-time check and T1 cover the first).
- Whether a pending instance of a deleted POSIX timer's signal survives `execve` on the running
  kernel (M15; F1 is correct either way).
- LLVM 24's `ExecuteAndWait` `EINTR` handling (M17; T6 pins it).
- libstdc++/libc++ `sleep_for` and `atomic::wait`, glibc/musl stdio partial-write loops, glibc/musl
  `posix_spawn` signal blocking (pinned by T7; static musl only in the Docker check).
- The `--filter` patterns of Step 8 and the environment of spawned test children (the leg's
  checks prove both).
- signal(7)'s restart list (Index issue 3).

---

## As built (2026-12-19)

Everything in Goal 1-4 is built and its targeted tests are green; the held gates are in the front
matter. The step report (`/tmp/ecorun/tier-build/reports/step04.md` during the build) has the test
counts and timings. Coordinator rulings acted on: R-B5 (scratch under `/tmp/ecorun/tier-build/step04/`,
not `/tmp/ecorun/tier/04/`), R-B6 (the `run-jit-run-e2e` family of targets was not run), R-B8 and
R-B9 (the untiered self-compile check).

### Names as landed

| name | where | note |
|---|---|---|
| `eco::platform::kSampleSignal` = 61, `kSampleSignalFlags` | `runtime/src/platform/SignalReserve.hpp` | as planned; the flags constant exists outside Windows only |
| `eco_signal_reserve`, `eco_signal_reserved` | `SignalReserve.{hpp,cpp}` | as planned. `reserve` returns `EINVAL` also for a number outside 1..127 |
| `addReservedSignals`, `ReservedExecState`, `ignoreReservedSignalsForExec`, `restoreReservedSignalsAfterFailedExec` | same | `ReservedExecState` holds at most 33 actions in fixed arrays (no allocation before an exec) |
| `ECO_TEST_SIGNAL_STORM_HZ`, `ECO_TEST_SIGNAL_STORM_REPORT` | `runtime/src/platform/ProgramStart.{hpp,cpp}` | see "The storm hook" below |
| `ECO_SIGNAL_STORM_HOOK` (macro, 1 when `ECO_TEST_HOOKS` on Linux), `eco::testSignalStormHandled()` | `ProgramStart.hpp` | new: the accessor lets a test wait for a number of handled signals instead of a time |
| target `run-signal-storm`, `test/scripts/run-signal-storm.sh <repo> <build> <out> [--with-eco-run-e2e]` | top-level `CMakeLists.txt` | report in `<build>/test/signal-storm/` |
| SYS_013 (new), SYS_003 (amended) | `design_docs/invariants.csv` | SYS_003 has six fields, not eight; the text was appended to the fifth |

`SignalReserve.cpp` is in the three runtime source lists, `eco-run-cache-test`, `mlir-equivalence`,
`aot-e2e-runner` and `eco-test` (`eco-test/CMakeLists.txt`, which the plan did not list and which
also compiles `Spawn.cpp` on its own).

### Tests as landed

| plan id | where | cases |
|---|---|---|
| T1 | `test/platform/SignalReserveTest.cpp` | `signal-reserve/SR-1` to `SR-4` |
| T2 | `test/eco-system-core/SignalTest.cpp` | `signal/reserved-refused` (SIG-05); failed before the change (`subscribed=1 listener=1 default=0`) |
| T3 | `test/platform/SpawnTest.cpp` | `spawn/S10`, with an ignored `SIGUSR2` as the control; failed before the change (`SigIgn` had bit 60) |
| T4 | `test/platform/EcoRunLaunchTest.cpp` | `EcoRunLaunch: launch-exec-ignores-reserved-signals` (failed before the change) and `launch-exec-failure-restores-reserved`; child modes `reserved`, `reserved-fail` |
| T6, T7 | `test/platform/EintrAuditTest.cpp` | `eintr-audit/EA-1` (control: the storm interrupts `nanosleep`) to `EA-7` (`ExecuteAndWait`). All passed at once: no FIX row was added |
| T8 | `test/platform/ProgramStartTest.cpp` | `program-start/PS-12` (three runs in one process, then a run under a foreign handler, which is skipped) and `PS-13` (nothing without the variable or with a bad value) |

No test asserts a rate or an upper bound on time: the storm cases check `handled == sent` after the
sender has ended, and PS-12's main waits for 200 handled signals, however long that takes.

### The storm hook: differences from Design 6

1. **The report line is `<pid> sent=<s> handled=<h> argv=<command line>`** (or `<pid> skipped
   argv=...`), not `<pid> <program> ...`. `ProgramHooks` has no program name and `runProgram` is
   given none, so the plan's `<program>` field did not exist; the process's command line
   (`/proc/self/cmdline`) names the program for every host without changing five hosts. The leg
   matches `<family>/src/<Name>.elm` in it.
2. **The storm ends when `runOnThisThread` returns, after `cleanupThread`**, not before it (a scope
   object on the frame). The thread is still alive there, so no signal goes to an ended thread, and
   the exit-time waits of the collector (M3) run under the storm too.
3. **The sender always sends at least one signal, and the line is written after the sender is
   joined and the mutator has made one more system call**, so a run that ends normally has
   `handled == sent >= 1` whatever its length (programs of the E2E suite run for less than a
   millisecond). A program that calls `exit` writes its line from `atexit` with the storm still
   running; its counts can differ by one.
4. **`SIG_IGN` is accepted like `SIG_DFL`** when the hook installs its handler (after F1 an exec'd
   `eco-run` starts with 61 ignored). A handler other than the hook's own means `skipped`, also
   when the signal was already reserved.
5. **The report write takes its own `SIGXFSZ`.** Three cases of `run-eco-run-tests` run `eco-run`
   under `ulimit -f`; the first storm leg lost them to the report's own write (status 153). The
   write now blocks `SIGXFSZ` and takes the instance it raised, as `EcoRunCache`'s report does.
6. **Linux only** (`tgkill`, `/proc`).

### The stress leg: differences from Step 8, and what it found

- Families: `eco-system/` (301 tests, 298 programs: three have a `COMPILE-ERROR` directive and run
  nothing), `elm-http/` (28), `elm-time/` (4), and `eco-kernel/` (21: `MVar`, `NativeDriver`,
  added because M17 and M23 are there). The plan's `--filter elm-kernel-time` selects nothing in
  `build/test/test`: the time kernel's unit tests are a separate binary that runs no program, so
  it is not a leg.
- The `eco-run` leg cannot match lines to programs (its script runs `eco-run` about 140 times, some
  of which never reach `main`); it checks that the suite passes, that no run was skipped or
  handled nothing, and that runs of the `eco-run` binary were stormed (139 of them, plus 11 native
  executables).
- Leg (d) is behind `--with-eco-run-e2e` and has never been run (held with Gate B2). Whether
  `aot-e2e-runner` passes the two variables to `eco-run` is **UNVERIFIED**.
- **Findings of the first run** (9 of 109 `run-eco-run-tests` cases failed; all four E2E families
  passed at once):
  1. Three `ulimit -f` cases: the hook's own report write (item 5 above). Fixed in the hook.
  2. Six gdb cases (`crash-in-resolver`, `crash-compile-thread`, `crash-compile-thread-speculative`,
     `crash-parked-listed`, `gdb-names`, `gdb-names-off`): gdb stops at a real-time signal by
     default, so it stopped at the first signal 61. Not a defect of the runtime, but it is what a
     user debugging a tiering `eco-run` will see. `test/eco-run/run-eco-run-tests.sh` now gives
     every gdb run `handle SIG61 nostop noprint pass`; SYS_013 says so; **05 must put the same line
     in `docs/eco-run.md`** when it makes `eco-run` send the signal.
  No blocking call on the mutator failed under the storm.
- A negative control of the checker (`ECO_SIGNAL_STORM_HZ=0`, one unknown family) fails with
  "no storm line for ...", "the filter ... selected no test" and "no run of the eco-run binary was
  stormed".

### F1: the evidence run (Step 5)

A scratch harness (`/tmp/ecorun/tier-build/step04/exec-race/race.cpp`: a child installs a handler
for 61, a second thread sends it to the exec'ing thread every 100 us with `tgkill`, the child calls
`replaceProcess({"/bin/true"})`), 1,000 children each way, Linux 6.12.90:

| state | exited 0 | killed by signal 61 |
|---|---|---|
| before F1 (nothing reserved, so nothing ignored) | 964 | 36 |
| after F1 (61 reserved) | 1,000 | 0 |

So the hazard of M15 is real for a signal sent by another thread: an instance pending on the
exec'ing thread survives the exec and meets the default action. Whether a deleted POSIX timer's
instance does the same stays **UNVERIFIED** (05's sampler is the first user); F1 covers it either
way.

### The audit, re-checked against the code (2026-12-19)

An independent reading of the six folders confirmed every class in the table and found no
mutator-reachable call that is unsafe under an `SA_RESTART` handler. Corrections and additions:

| row | correction |
|---|---|
| M2 | `EcoUnitScheduler.cpp:504` (`runAll`) runs on the loading thread before `runProgram`, not in a demand pause; `:564` is the demand pause, `:683` the exiting thread. Class unchanged |
| M7 | `Terminal.cpp:162` is `restoreAtFatal` (any thread, before a fatal exit); the at-exit restore goes through `restoreOriginal` (`TCSADRAIN` with the `EINTR` loop, M6) |
| M17 | also `EcoNativeDriver.cpp:864` (clang-cl, Windows) and the JVM lowering body (`NativeDriver.cpp:136` to `EcoJvmDriver.cpp`, `JarWriter.cpp`): pool waits and regular files, no child process. `ExecuteAndWait` is pinned by EA-7 (20 children of 0.3 s, exit code 7 reported each time) |
| M18 | `System.cpp:299` is `fflush(nullptr)` before `exit`, not a print; `Crash.cpp:27` also calls `backtrace_symbols_fd` (diagnostic, just before termination) |
| M21 | `markMainStarted` is at `EcoLazyEngine.cpp:1465-1472`. The storm (unlike 05's sampler) is already running when the ready file is written; still a regular file |
| M27 | on the mutator only the `exit` line, when the guest calls `exit` |
| M28 | the mutator also writes `[timeline]` lines at every lazy pause (`LazyEngine::resolve`) |

| new row | site | call | class |
|---|---|---|---|
| M30 | `system-kernel/src/eco-system/Core/FdChannel.cpp:610-616` (`State::wake`) | `write` of one byte to the channel's non-blocking wake pipe, on every `requestRead`/`requestWrite`/`close`/`shutdown` | S-loop |
| M31 | `HttpStream/HttpTransfer.cpp:283` (`abortLocked`: `curl_multi_wakeup`), `:738` (`curl_global_init`) | libcurl **is** called on the mutator for a cancel and at first use (the transfers themselves are not) | S-benign: the result is ignored and the transfer thread's `curl_multi_poll` wait is bounded. libcurl's own `EINTR` handling **UNVERIFIED** |
| M32 | `WebSocket/WsHandshake.cpp:174` (`RAND_bytes` for the handshake key), `Tls/TlsContext.cpp:266` (`OPENSSL_init_ssl`) | OpenSSL **is** called on the mutator for these two | S-lib: `getrandom` of at most 256 bytes is not interrupted once the pool is initialised. OpenSSL's retry **UNVERIFIED**; a failure there aborts |
| M33 | `Core/IoReactor.cpp:677-680` (`closeAll`), `:691` (`quiesce`), `~UnitScheduler` (`pthread_join`), `EcoLazyEngine.cpp:90-93` (`blockForever`) | condition-variable waits and a join at stop and exit; `sleep_for` in an endless loop | S-lib |
| M34 | `runtime/src/platform/StackMapSection.hpp:165-193` | `fopen`/`fread` of the program's own executable in `installStackMap` (native and embedded programs) | S-file |
| M35 | `PlatformVirtualMemory_posix.cpp:112-123`, `System/System.cpp:139`, `RuntimeExports.cpp:458-467` | `/proc` reads through stdio | S-file |
| M36 | `ThreadLocalHeap.cpp:252` (`ECO_LARGE_PTR_TRACE`), `EcoRunDriver.cpp:243, 313-390` and `EcoJvmNativeAPI.cpp:76` (`llvm::errs()`) | single diagnostic writes | S-benign (as M28) |
| M37 | `runtime/src/platform/Spawn.cpp:587` | `open("/dev/null")` with no `EINTR` retry | S-file (a device open that never blocks) |

So the plan's sentences "libcurl ... never on the mutator" and "OpenSSL runs on the reactor
thread" are true of transfers and of TLS I/O, not of every call into the two libraries; SYS_013
says "libcurl transfers".

**Found on the way, state unchanged (not fixed, index Part 9, 04 Q3):**

- `system-kernel/src/eco-system/Core/SocketUtil.cpp:94-98` (`closeQuietly`) retries `close` on
  `EINTR`. On Linux it is dead code: its two callers are in the branches for platforms without
  `SOCK_CLOEXEC` / `accept4`. On macOS and the BSDs it runs on pool workers and the reactor.
- `HttpServer/HttpServerService.cpp:30-35` (`closeFd`) retries `close` on `EINTR`; callers `:273`
  and `:279` in `listenOn`, on a pool worker.

### Other deviations

- **`JitTier/PackedLinkFaultsRunningCode` and the packed half of `JitTier/LinkFreshWhileRunning`**
  (a clean-up carried from step 03, not in this plan): the control passes with
  `control not observed` when its child ends normally without a fault, and still fails on any
  other end. Pinned to one CPU (`taskset -c 0`) both still faulted here, so that line has not been
  seen printed.
- The plan's Gates name `build/test/test` (all of it), `stress-test` and a tiny-nursery
  `stress-test`: held by the coordinator's brief. Run instead: the new cases, `--filter Jit`,
  `--filter Unit`, `eco-system-core-test`, `run-eco-run-tests`, `run-eco-run-cache-test`,
  `run-eco-unit-digest-test`, `check-run-cache-env` and its self-test, the three TSan drivers,
  and the object hashes (10 AOT objects and 13,934 tier-0 files equal to step 03's).
- No file under `runtime/src/allocator/` changed.

### For step 05

- Reserve with `eco_signal_reserve(eco::platform::kSampleSignal)`; on a non-zero result turn
  tiering off with reason `timer`. Install the handler with `eco::platform::kSampleSignalFlags`.
- The storm hook and the sampler exclude each other per run: a run that finds the sampler's
  handler is `skipped` by the hook, and `run-signal-storm` fails on a skipped run. A storm leg
  therefore needs tiering off, or the sampler must yield to the storm's handler in test builds.
- After F1 an `eco-run` started by `eco run` begins with signal 61 ignored: install the handler
  with `sigaction` whatever the action found is (`eco_signal_reserve` accepts `SIG_IGN`).
- `docs/eco-run.md`: the declared difference (a guest's `SignalService` cannot subscribe 61) and
  the gdb line `handle SIG61 nostop noprint pass`.
- M21 and M27 (the unit log's `writeAll` and the cache report's `writeLine`) still have no
  `EINTR` or short-write loop.

