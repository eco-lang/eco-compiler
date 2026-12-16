---
status: not-started
updated: 2026-12-15
---

# JVM backend: replace the FFM libc calls with pure Java

## What the user asked for

Re-implement in Java the C library functions the JVM kernels call through the FFM API
(`java.lang.foreign`), so that a jar eco produces makes no direct C calls. It should run wherever a
JVM runs, with no special C library and no `--enable-native-access` grant.

## Where things stand

E7 (`plans/jvm-phase2-00-master.md`) allowed FFM "where POSIX behaviour is pinned by a test and has no JDK
equivalent". Two classes use it (JVM_IO_003). Both are Linux-only, both are used only when native
access is granted (JVM_IO_004), and both already have a JDK fallback whose differences are
documented (JVM_E8_001; `design_docs/theory/backend/jvm-backend.md`, rows "Child processes without
native access", "Terminal without native access", "`st_blksize`, `st_blocks`, birth time without
native access").

| Class | libc functions | Used by | Existing fallback |
|---|---|---|---|
| `system-kernel/jvm/src/eco/kernel/system/io/Posix.java` | `posix_spawn`, `posix_spawnp`, `posix_spawn_file_actions_{init,destroy,adddup2,addchdir_np}`, `posix_spawnattr_{init,destroy,setflags,setsigdefault,setsigmask}`, `sigemptyset`, `sigaddset`, `waitid`, `waitpid`, `kill`, `pipe2`, `open`, `read`, `write`, `close`, `poll`, `statx`, the `environ` symbol | `io/proc/Child.java`, `io/proc/ChildJobs.java`, `io/fs/FsOps.java` | `ProcessBuilder`; `Process` streams; `destroy`/`destroyForcibly`; estimated `st_blksize`/`st_blocks` |
| `system-kernel/jvm/src/eco/kernel/system/Terminal.java` (nested `Native`) | `isatty`, `ioctl(TIOCGWINSZ)`, `tcgetattr`, `tcsetattr` | the Terminal kernel | `isatty` from `/proc/self/fd`, size and raw mode through `stty` |

The kernels only ever send SIGTERM or SIGKILL (`Child.signal`), and `ProcessHandle` covers both.

Not in scope, because none of them is a C call:
- `eco.kernel.system.io.Signals` (`sun.misc.Signal` by reflection);
- `UnixPeers` (`jdk.net.ExtendedSocketOptions.SO_PEERCRED`, a supported JDK API);
- reads of `/proc/self/{environ,status,exe}` in `System.java` and `GC.java`.

These last are Linux-specific but already degrade without an error. The plan lists them for the
portability review in step 4.

## What pure Java cannot reproduce

The JDK has no API for any of the following. Each becomes, or stays, a documented difference
(E8, JVM_E8_001):

| Native behaviour | Pure-Java result |
|---|---|
| A detached child in a new session (`POSIX_SPAWN_SETSID`) | It stays in the parent's session and process group, so a terminal Ctrl-C also reaches it. |
| A death by signal n | Reported as exit status 128+n (the JDK's encoding). A real exit with status 128+n can't be told apart from it. |
| Child signal dispositions and mask reset explicitly | Whatever the JDK's `jspawnhelper` gives. Step 0 measures it. |
| `environ` order for the child's environment | `System.getenv()` order is unspecified. `/proc/self/environ` keeps the order on Linux; elsewhere the order is sorted. |
| `st_blksize`, `st_blocks` | Estimated: 4096, and the size rounded up in 512-byte units. |
| `isatty` per descriptor | `System.console()` / `Console.isTerminal()`, which answers for stdin and stdout together. Linux can keep `/proc/self/fd`. |
| Window size, raw mode (termios) | Only through the external `stty` program, on Unix. No terminal control on Windows. |

## Decisions (proposed; the user confirms)

- **P1 — No FFM, no JNI, no restricted methods** anywhere in `jvm/`. E7 is amended to "plain Java and the
  JDK only", and a guard enforces it (step 3).
- **P2 — External helper programs.** Keep `stty` for terminal size and raw mode where it exists,
  because Java has no other way to do it; without it the terminal is treated as not raw-capable and
  has no size. Add no new helpers: no `setsid` or `kill` binaries in the spawn path.
- **P3 — Tests that pin native-only behaviour** get `-- SKIP-JVM:`, or a JVM expectation, only with
  the user's approval. Step 0 produces that list before any code changes.
- **P4 — Launches drop the grant.**
  - eco-jvmc stops writing `Enable-Native-Access: ALL-UNNAMED` into jar manifests.
  - `run-jvm-e2e.js`, `jvm-selftest`, `examples/benchmarks/run.mjs` and the bootstrap scripts stop
    passing `--enable-native-access`.
  - The `-Deco.posix` property and the runner's `--no-native-access` option go away.

## Steps

**0. Measure the scope (no code changes).** With the current tools, run each of these once without
native access (`--no-native-access`, and `-Deco.posix=off` for the self-tests):
- the JVM E2E full tier and stress;
- `jvm-selftest`;
- `test/jvm/selftest/kernel/ChildProcessTest.java` and `SystemCoreTest.java`.

Record:
- every failure and output difference, grouped by the table above;
- what `jspawnhelper` leaves as the child's signal dispositions and mask (a small test child that
  prints them).

Take this to the user for P3. If the list is empty, P3 is moot.

**1. Child processes on `ProcessBuilder` only.**
- `Child.spawn` becomes the current `spawnJdk`:
  - `Redirect.DISCARD` for the null descriptor modes;
  - `Redirect.INHERIT` for inherited ones;
  - `ProcessBuilder.directory` for the working directory;
  - the environment built by `SpawnSpec.buildEnv` from the ordered source above.
- Waiting moves to `Process.onExit()` or `waitFor` on a platform thread, keeping WaitService's
  reap-on-the-eco-thread order (status published to the eco thread, no signal after reap).
- `ChildJobs`'s `poll` loop over raw fds becomes one reader per stream, on virtual threads, feeding the
  same collector. Output and exit ordering must stay what the tests pin; that is the step's risk, and
  the step 0 run is its baseline.
- `Child.signal` uses `destroy`/`destroyForcibly`. The 128+n decoding in `ChildJobs` (line 430) becomes
  the only path.

**2. Files and terminal.**
- `FsOps.statList` keeps its estimates; the `Posix.statxBlocks` branch goes.
- `Terminal`:
  - delete `Native`;
  - `isatty` through `Console.isTerminal()`, refined on Linux by `/proc/self/fd`;
  - size and raw mode through `stty` as today (P2).
- Delete `Posix.java`.

**3. Launch and guard.**
- Make the P4 changes:
  - `EcoJvmDriver.cpp:435`, the manifest attribute, and its jar-output test expectation, which is a
    test contract change for the user;
  - `test/scripts/run-jvm-e2e.js` (`nativeAccessOpts`);
  - `test/jvm/CMakeLists.txt` (`jvm-selftest`);
  - `examples/benchmarks/run.mjs` (`jvmBase`);
  - `test/scripts/jvm-bootstrap.sh` and the J2 line in `design_docs/jvm-backend/strings-bytes-lists.md §1.1`.
- Add `test/scripts/check-jvm-no-ffm.sh`. It fails if any class built from `jvm/` references
  `java/lang/foreign/*` or `Module.isNativeAccessEnabled`, or carries `@SuppressWarnings("restricted")`
  in its source. Wire it in beside the other JVM guards.

**4. Portability review.**
- List every remaining Linux-only path in `jvm/kernel` and `jvm/runtime`:
  - `/proc/self/*`, `/dev/null`, `/dev/tty`;
  - Unix-domain sockets;
  - `SO_PEERCRED`;
  - `sun.misc.Signal` names.
- For each, state what happens on macOS and Windows; each must degrade without crashing.
- Add a smoke run with `-Dos.name` left alone on a non-Linux JVM if one is available. Otherwise record
  it as untested.

**5. Docs and invariants.**
- E7 note in the phase-2 master.
- Rewrite JVM_IO_003 as "no native calls"; retire JVM_IO_004, or turn it into "no launch grants
  native access". Amend JVM_DRIVER_001 (manifest) and JVM_E8_001's table rows: the three "without
  native access" rows become the only behaviour, plus anything step 0 adds.
- Update `docs/jvm-backend.md`, the theory page §E7, and the codegen README (manifest).

**6. Gates and measurement.**
- Gates:
  - E2E full tier with `--strings-check --box-census`, normal and forced-chunk;
  - stress; forbid;
  - `jvm-selftest` and the kernel tests; fixtures;
  - every guard, including the new one;
  - kernel ABI;
  - `jvm-bootstrap all` (fixed point; determinism at 1/4/12 CPUs);
  - native `elm-tests` and `full` with `ECO_HOME` unset (native output must not change).
- Measurement, under the unloaded-machine rule:
  - the whole benchmark suite against the phase 6 final results, since dropping the flag may move
    JIT outcomes (word-freq was 17% slower with it, cause unknown);
  - 3 J2 and 3 J2jar self-compiles, labelled.

## Order and owners

After the phase 6 regression fixes (P6-06) land. One owner for `system-kernel/jvm/src/eco/kernel/system/io/**` and
`Terminal.java`. One owner for the launch files (step 3), the C++ manifest change included. The rules in
`/tmp/jvm6/IMPL.md` apply (heavy lock, staging, no install before the gates pass, tests not edited
without approval).

## Done when

- No class in `jvm/` makes a restricted or FFM call, and the guard enforces it.
- No launcher or manifest grants native access.
- Every gate passes, with any test change approved by the user.
- The documented-differences table matches the code.
- No benchmark row or self-compile figure is slower beyond its spread.
