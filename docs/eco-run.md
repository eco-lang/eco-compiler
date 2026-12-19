# Running programs with `eco run`

`eco run` compiles an Elm program and runs it at once, in memory, without writing an executable:

    eco run src/Main.elm [flags] [-- program arguments]

It builds the program as `eco make` does, writes the program's MLIR to a file for this run, and
replaces itself with `eco-run`. `eco-run` reads and optimises the whole module, then turns each
function into machine code, links it in memory and runs it in the same process. It does this
lazily: a function is compiled the first time it is called (see "Lazy lowering"). On Windows,
read the warning under "Platform support" first.

## Flags

`eco run` takes the flags of `eco make` that choose how the program is built: `--optimize`,
`--debug`, `--builddir=<name>`, `--local-package=<pkg=path>`, `--config=<file>`, `--stats`,
`--no-cache`, and the settings flags (`--opt-level`/`-O`, `--mono-engine`, `--mono-lss`,
`--mono-lss-report`, `--inline-threshold`, `--inline-report`, `--borrow`). `--split-codegen` and
`--parallel-opt` are accepted and ignored: they apply to `eco make` only. `--output`, `--report`,
`--docs`, `--sourcemaps` and the other flags that only make sense for `eco make` are refused.
`eco run --help` lists them all.

While it compiles, `eco run` prints nothing on stdout. Compile errors go to stderr, and so does one
line when packages have to be downloaded.

## Program arguments and `--`

Everything after the first `--` goes to the program unchanged, later `--` and `-x` arguments
included. `eco run src/Main.elm -- --help` gives `--help` to the program, not to `eco`. The
program sees `[argv0, args...]`, where `argv0` is the `.elm` path as you typed it.

## Dev and optimized mode

Without `--optimize`, `eco run` builds in dev mode: `-O0`, and the build's files in the `dev`
folder under `eco-stuff/<version>/`. With `--optimize` it builds in optimized mode, which refuses
uses of `Debug` unless `--debug` is also given, as for `eco make`. Every function is compiled at
the level of the mode (or of `--opt-level`), lazily or not: `eco run` always hands its level to
`eco-run` as `-O<n>`.

`eco-run` run directly has the same defaults: `-O0` unless told otherwise, and `--optimize` for
`-O2` (see "`eco-run` as a tool"). It only sets the level: the MLIR it reads is already built, so
dev or optimized mode of the front end is whatever the file was built with, and `eco-run
--optimize` does not refuse a program that uses `Debug` (it cannot see such uses in MLIR), unlike
`eco make --optimize`. For code as fast as `eco run --optimize` gives, build the MLIR with
`eco make --optimize --output=x.mlir` and run `eco-run --optimize x.mlir`.

## Lazy lowering and `--eager`

Before the program's `main` runs, `eco-run` parses and optimises the whole module and compiles
only what `main` needs first: the global initialisers, and `main` with the functions certain to run
with it. Every other function is compiled the first time it is called, together with the functions
certain to run with it. Such a group is a **unit**. The program waits while its unit is compiled.
This wait is a **pause**, and the lowering report counts pauses. Later calls of the function cost
one extra jump. A short run therefore compiles only the part of the program it uses.

`--eager` (or `ECO_JIT_EAGER=1`) compiles every unit before `main`. Use it to compare, or for runs
where pauses must not happen; the program behaves the same. `--jit-threads=<n>` (0 to 256) sets how
many threads compile units; 0, the default, means as many as the machine has CPUs available, at
most 8.

`ECO_JIT_UNIT_MAX_OPS=<n>` caps the size of a unit, in MLIR operations (default 1024). It is a
tuning and testing knob: `0` makes every function a unit of its own. It changes the machine code,
so cached objects are keyed by it.

`ECO_RUN_UNIT_LOG=<prefix>` writes the unit plan and a timeline of every unit compiled to five CSV
files, `<prefix>.{functions,plan,events,code,objects}.csv`. It is for studying pauses. With
`--tier=on` a sixth, `<prefix>.hot.csv`, is written when the program ends (see "Tiering").

## Tiering (`--tier`)

`--tier=on` makes `eco-run` find out, while the program runs, which units the program spends its
time in, and compile those again at `-O2` on idle compile threads. When such a unit's `-O2` code
is linked, later calls of its functions run it; calls already in progress finish in the `-O0`
code. The program's output is that of a run without it. It is for a program started at `-O0` (the
default level): it starts as fast as `-O0` does and, once it has run for a while, runs close to
`-O2` speed. The default is `--tier=off`. `ECO_RUN_TIER=off|on` sets it when no option does; any
other value is a start-up error that names the variable.

A unit is compiled again at most once, never before `main`, and only if it is at most 2048
operations and not one of the few units linked at start for their calling convention. The work is
done by up to two compile threads that neither serve first calls nor compile ahead (on a machine
with too few CPUs for that, by a speculative thread when it has nothing to compile ahead). They
run at low priority, wait when memory is short, and stop at once when the program ends; a unit
whose second compilation fails for any reason simply stays at `-O0`. Linking the new code needs
at least 64 MiB of the code slab free.

A timer on the program thread's own CPU time interrupts that thread with real-time signal 61; the
handler notes where the thread was. A second thread adds the notes up per unit, and calls a unit
hot once it has 10 ms of sampled CPU time. `ECO_RUN_TIER_HOT_MS=<n>` changes the 10 (a whole
number of milliseconds, 0 to 3600000; anything else is a start-up error). The timer's period is
1 ms, but Linux delivers such a timer on its scheduler tick, so a signal arrives at most every
4 ms on most kernels and stands for all the periods since the last one (its weight). Time spent in
the runtime or in `eco-run` itself, also when a unit called it, is counted as `host` and for no
unit.

Tiering is off at `-O2` and `-O3` (there is nothing to tier up to), with `--eager`, where lazy
lowering is off, with one compile thread, under `ECO_CALL_CENSUS`, when signal 61 cannot be had or
the kernel refuses the timer, and when `eco-run` starts under a debugger or another tracer.
`ECO_RUN_TIER_HOT_MS=0` treats every unit as hot from its first call and needs no timer; it is
for testing.

`eco-run --verbose` prints `eco-run: tier: on (to -O2, <k> threads, hot 10 ms)` or `eco-run: tier:
off (<reason>)`, where the reason is `default`, `--tier=off`, `ECO_RUN_TIER=off`, `level`, `eager`,
`platform`, `one compile thread`, `membarrier`, `timer`, `census` or `debugger`. While the program
runs it prints `eco-run: tier: not tiering <function>: tier-0 ABI changed: <names>` for a unit
that can never be switched, `eco-run: tier: abandoned <function>: <reason>` for a unit whose second
compilation or link failed, and `eco-run: tier: stopped (tier split facts: <reason>)` if the
preparation for `-O2` failed (the run goes on at `-O0`). When the program ends it prints
`eco-run: tier: <n> samples, <s> s sampled CPU, <k> units over 10 ms, <d> dropped` and
`eco-run: tier: <p> units tiered up of <q> queued (<a> abandoned, <c> cancelled), <s> s lowering
and linking, <s> s facts, <e> first calls into tier-1 code`.

With `ECO_RUN_UNIT_LOG`:

- `<prefix>.hot.csv` has a first line `# eco-run hot samples v1` with `key=value` pairs
  (`period_ns`, `samples` (signals), `weight` (periods they stand for), `dropped`, `stray`,
  `overlaps`, `log_full`, `host_s`, `engine_s`, `theta_ms`, `tier1_s` (the sampled CPU spent in
  `-O2` code)), and one row per sampled unit: `unit,samples,cpu_s,state,over_s`. `state` is the
  unit's tier state when the run ended (`ineligible`, `cold`, `queued`, `lowering`, `linking`,
  `hot`, `abandoned` or `cancelled`); `over_s` is when the unit was found hot, in seconds after
  `main` started, and is empty for a unit that never was.
- `events.csv`'s first line says `tier=<off|on> tier_hot_ms=<n> tier_level=2 tier_threads=<k>
  tier_eligible=<n>`. Each unit compiled again has one row
  `unit,tier,,<hot_s>,<start_s>,<lowered_s>,<published_s>,,<thread>,<object_bytes>,none,<outcome>`:
  when it was queued, when its second compilation started and ended, when its code was switched,
  the compile thread that compiled it, and `hot`, `abandoned`, `cancelled` (the program ended
  first) or `fatal`. A run with tiering on ends with a row `-5,tier-check,...` whose last column
  is `entries=<first calls that entered -O2 code> first_calls_tier0=<n> published=<units
  switched>`.
- `code.csv` has a fourth column `tier`: `0` for the code a unit starts with, `1` for its `-O2`
  code. A function that was compiled again has a row of each.
- `objects.csv` has a row of kind `hot` for each `-O2` object linked.

`benchmarks/eco-run-tiering-hotcheck.py` compares a `hot.csv` with a perf attribution of the same
run. In a crash report and in the perf map the `-O2` code of a function `f` is named
`__eco_hot.f`, the code it started with `__eco_body.f`.

## Speculative lowering

While the program runs, spare compile threads compile units the program has not called yet, so
that later first calls wait less or not at all. They only compile: a unit is linked, and its code
becomes reachable, at its first call, on the thread that serves first calls.

`--speculate=off|plan|refs` chooses the policy. `refs` (the default) takes first the units that
the units called so far refer to; `plan` takes every unit in plan order; `off` takes none. From a
function the program has called, `refs` follows every reference (a call, a closure it creates, any
other function or global it names); from a unit it has only compiled ahead, it follows direct
calls only, so the closures that speculated code would create are not compiled ahead. The small
wrapper functions through which closures are applied are never compiled ahead on their own (each
is compiled at its first call, which is quick); a reference to one counts as a reference to the
function it wraps. On the compiler's own optimized build this spends about 40 % less CPU on code that is
never called than following every reference at every step, and finishes about 4 % sooner.
`ECO_RUN_SPECULATE` sets the policy when no option does; any other value is a start-up error that
names the variable. Speculation is off with `--eager`, with one compile thread (`--jit-threads=1`,
or one available CPU), and where lazy lowering is off. `eco-run --verbose` prints
`eco-run: speculate: <policy>`, or `eco-run: speculate: off (<reason>)`.

Speculation is bounded, so that it follows what the program does and stops when the program
settles. With `refs` it compiles only units within three references of a function the program has
actually called (a call of a speculatively compiled function counts, and extends the reach from
there). With either policy, no new speculative job starts once the program has made no first
call (a call of a function not yet linked) for 100 ms, or for a tenth of the time it has run
since `main`, whichever is longer; the next first call starts it again. A benchmark that has
warmed up therefore runs without background compilation, while a long run that keeps reaching new
code, such as the compiler, keeps it.

After `main` starts, one compile thread serves first calls and the others speculate. The cost:
CPU on those threads, which run at a lower priority (nice +10); up to 256 MiB of compiled but not
yet linked code held in memory; no new job while free memory (the system's or the cgroup's) is
below 1 GiB plus an allowance per job; and, at exit, a short wait while running jobs stop (the
`eco-run: speculation exit wait` row of the report).

A unit that fails to compile ahead of time is never reported. It is compiled again when the
program first calls it, and only a failure there ends the run (see "Exit status"). This includes
an LLVM fatal error in a speculative job: that compile thread is parked for ever (it keeps its
memory and does no more work, so the run has one compile thread fewer), and the program goes on.
`eco-run --verbose` then prints at exit `eco-run: speculative lowering failed for <k> units
(lowered on first call)`, and a later crash report lists the parked thread.

**Where lazy lowering is on.** On Linux x86-64 (glibc builds and the static musl bundle), by
default. On macOS arm64 `eco-run` runs eagerly until the lazy engine's Mac check passes, and on
Windows it always runs eagerly in this release. `eco-run --verbose` then prints
`eco-run: lazy: off (platform)`.

## Exit status

- The program's own status: the code it passed to `exit`, or the exit code it set.
- After a crash, death by the same signal as the native executable would die by, after the crash
  report (see "Crash reports").
- **125** when `eco-run` fails before the program starts: bad arguments, an unreadable or invalid
  MLIR file, a lowering or link failure, a function missing from the runtime, an invalid heap
  configuration, a full code slab. There is always a line starting `eco-run: `. 125 also when
  compiling or linking a unit fails **after** the program started: the line then names the
  function, and the program's output up to that call has already been written. A program that
  itself exits 125 cannot be told apart by the status alone; tools can, with `--ready-file`.
  A cached object that fails to load is deleted and compiled afresh; that is not an error. An
  internal LLVM assertion ends `eco-run` by `SIGABRT`.
- **1** from `eco` itself: compile errors, no `main`, a refused `Debug`, a bad setting, or
  `eco-run` not found (`CANNOT RUN`, which names the kept MLIR file).

## Differences from the native executable

- Start-up takes longer, and peak speed can differ.
- `System.applicationPath` is the path of the `eco-run` binary, so a program cannot start itself
  again. Build it with `eco make` for that.
- `argv[0]` is the `.elm` path as typed under `eco run`; under `eco-run` alone it is
  `--program-name`, by default the MLIR file's name without its extension.
- Short pauses the first time a part of the program runs (lazy lowering), where a native
  executable has none.
- The crash report on stderr (see "Crash reports").
- `eco-run` reserves real-time signal 61 for its sampler, whether `--tier` is on or not; an
  embedded `SignalService` cannot subscribe it. Elm programs can subscribe only `SIGINT`, `SIGTERM`
  and `SIGWINCH`, so no Elm program sees a difference.
- The memory allocator is `eco`'s: glibc malloc in glibc builds, jemalloc in the static musl
  bundle. A native executable from the musl bundle uses mimalloc.
- In the musl bundle, extra threads get 8 MiB stacks by default; a native musl executable's get
  128 KiB.
- `ECO_*` runtime variables also configure the compile, which runs first, in `eco`. A value the
  runtime rejects stops `eco`.
- Programs that need a port host (`.so`, `.node`, `examples/cpp-ports`) do not run.

## Finding `eco-run`

`eco run` starts the `eco-run` named by `ECO_RUN` if that is set and not empty (it does not fall
back to anything else). Otherwise it starts `eco-run` beside `eco`, and otherwise, when `eco`
itself is in a build tree, that build tree's `eco-run`. Keep `eco-run` beside `eco` when you move
the bundle.

## The object cache

`eco run` passes `eco-run` a cache directory, `eco-stuff/<version>[/<builddir>][/dev]/jit-cache`.
The cache holds one entry per unit, plus the data unit, so after an edit only the units the edit
touched are compiled again; the block of stubs is rebuilt on every run. A hit skips compiling the
unit. Each directory is capped at 1 GiB (`ECO_RUN_CACHE_MAX_SIZE=<n>[K|M|G]`); above the cap the
least recently used entries go.

`eco run --no-cache` uses no object cache, and no front-end caches either. `ECO_RUN_CACHE=0` turns
off only the object cache. `ECO_RUN_CACHE_REPORT=<file>` appends one line per cache decision to
the file. `eco-run --verbose` prints `eco-run: cache: ...` lines. To clear the cache, delete the
`jit-cache` folder, or `eco-stuff`. `eco-run` alone has no cache unless it is given
`--cache-dir=<dir>`.

## Crash reports

When the program dies by a fatal signal (`SIGSEGV`, `SIGBUS`, `SIGILL`, `SIGFPE`, `SIGABRT`, and
`SIGTRAP` on arm64), `eco-run` prints a report on stderr, then ends by that same signal:

    eco-run: crash_null: fatal signal 11 (SIGSEGV), fault address 0x0
    eco-run: backtrace (frame pointers; frames without one are not shown):
    eco-run:   #0 0x00007fa340003006 __eco_body.Crash_null+0x6 [jit]
    eco-run:   #1 0x00007fa340003019 __eco_body.Crash_outer+0x9 [jit]
    eco-run:   #2 0x00007fa34000302e __eco_body.eco_main+0xe [jit]
    eco-run:   #3 0x000055c88fa01280 ??

The report is on by default; `ECO_RUN_CRASH_REPORT=0` turns it off. The tag of each frame says
where its address is:

- `[jit]`: JIT-compiled code. A function `f`'s code is `__eco_body.f`.
- `[jit stub]`: the stub `f`, one jump to `__eco_body.f` (or to the lazy compiler before the
  first call). perf, jitdump and gdb show the same names.
- `[eco-run, nearest export]`: code of `eco-run` itself, named by the nearest runtime entry point
  below the address.
- `??`: anything else.

Frames without a frame pointer are not shown, and the caller of such a frame may be missing too:
the walk goes on from the frame pointer register, which still holds the caller's own frame record,
so the next frame shown is the caller's caller. The same happens for a crash on the first
instructions of a function, before its frame record is complete. By default only functions that
can reach a garbage collection have a frame pointer, so a crash in code that never allocates may
show frame 0 alone. `ECO_FP_LEAF=0` gives every function one, at a small cost (and a separate cache
entry).

The process still ends by its signal, so shells see the same status as for a native executable.
A core dump holds the same registers and memory, but its signal information differs: the report
raises the signal again before it returns, so the core's `$_siginfo` shows `si_code` `SI_TKILL`
and no fault address. The fault address is the one in the report's first line.

The report is written to stderr with plain `write`s. If stderr is a terminal or pipe that the
program set non-blocking and it is full, lines can be lost. A crash inside the object cache's
writer thread, which blocks every signal (JITC_003), ends the process without a report.

When two threads crash at once, the first one writes the report and its signal ends the process;
the other waits for it (at most a few seconds) and prints nothing.

Other first lines:

- `eco-run: <program>: stack overflow (fatal signal 11 (SIGSEGV)); the program stack is 64 MiB`,
  also when it happens while the program's top-level values are computed, before `main`.
- `eco-run: internal error: fatal signal <n> (<name>) before the program started`: a crash of
  `eco-run` itself, or a crash on a thread `eco-run` does not register (the GC's helper threads,
  the runtime's service threads), which also gets frame 0 alone.
- `eco-run: internal error: fatal signal <n> (<name>) on a JIT compile thread while lowering
  <function>`: a crash or assertion inside the code generator, at any time, ending in
  ` (speculative)` when the unit was being compiled ahead of its first call.

After the backtrace, a line `eco-run: compile thread <k>: parked after LLVM error: <reason>` names
each compile thread that speculation parked (see "Speculative lowering").

## The code slab

All JIT code and data of a run live in one reserved address range, 1.5 GiB by default. That is
address space, not memory: pages are committed as they are used. `ECO_RUN_CODE_SLAB_MB` sets the
size, at most 2048. A program that does not fit fails with 125 and a message naming the variable.
A `ulimit -v` below the slab size makes `eco-run` fail at start with
`cannot reserve the JIT code slab`. `eco-run --verbose` prints how much a run used:
`eco-run: JIT code slab: <used> of <size> bytes, <k> stack map sections`.

## Environment variables

- `ECO_RUN`: which `eco-run` binary `eco run` starts.
- `ECO_RUN_*`: settings of `eco-run` that never change the compiled code: `ECO_RUN_CACHE`,
  `ECO_RUN_CACHE_MAX_SIZE`, `ECO_RUN_CACHE_REPORT`, `ECO_RUN_CODE_SLAB_MB`,
  `ECO_RUN_REPORT_LOWERING`, `ECO_RUN_SPECULATE`, `ECO_RUN_TIER`, `ECO_RUN_TIER_HOT_MS`,
  `ECO_RUN_UNIT_LOG`, `ECO_RUN_PERF_MAP`, `ECO_RUN_JITDUMP`, `ECO_RUN_DEBUGGER`,
  `ECO_RUN_CRASH_REPORT`.
- `ECO_JIT_*`: settings that change the objects or how they are linked, and so are part of the
  cache key: `ECO_JIT_UNIT_MAX_OPS`, `ECO_JIT_LINKER` (`jitlink` or `rtdyld`; JITLink is the
  default on Linux x86-64) and `ECO_JIT_TLS` (`0`: JIT code calls for the thread-local words
  instead of reading them inline). One exception: `ECO_JIT_EAGER=1` (the same as `--eager`)
  changes when units are compiled, not what they are, so it is not part of the key.
- The heap and GC variables `ECO_GC_*`, `ECO_HEAP_*`, `ECO_NURSERY_*`, `ECO_TENURE_*`, as for a
  native executable, plus the diagnostic `ECO_GC_WALK_CHECK`.
- `ECO_LOWERING_STATS_CSV` (the report as CSV) and `ECO_FP_LEAF`.
- `JITDUMPDIR` (jitdump only).

[options.md](options.md) describes each in detail.

## Profiling and debugging

**perf map.** With `ECO_RUN_PERF_MAP=1`, `eco-run` writes `/tmp/perf-<pid>.map`, one line per
JIT function, as each unit is linked, before its code can run. perf reads it to name JIT frames:

    ECO_RUN_PERF_MAP=1 perf record --call-graph fp -- eco run --optimize src/Main.elm
    perf report --no-children --sort sym

Frames show as `__eco_body.<function>`. perf ignores a map owned by another user: record and
report as the same user, or use `perf report -f`. The maps are not removed; delete
`/tmp/perf-*.map` now and then. A map of the same name left by an earlier process of yours is
emptied first; if the name is a symbolic link, or a file that is not yours (or has another link),
`eco-run` warns, writes no map and goes on. Under `ulimit -f` the map stops growing at the limit
with one warning; the run goes on.

**jitdump.** With `ECO_RUN_JITDUMP=1`, `eco-run` writes a jitdump file for `perf inject --jit`,
under `$JITDUMPDIR/.debug/jit` (else `~/.debug/jit`). It needs the JITLink linker on Linux; elsewhere
`eco-run` warns and ignores it.

    JITDUMPDIR=/tmp/jd ECO_RUN_JITDUMP=1 perf record -k 1 -g -- eco-run -O2 main.mlir
    perf inject --jit -i perf.data -o perf.jit.data
    perf report -i perf.jit.data --no-children --sort sym

jitdump does not see the stubs (they are never linked); add `ECO_RUN_PERF_MAP=1` to name them too.
Delete `~/.debug/jit` now and then. If the jitdump file cannot be written to the end (a full disk,
`ulimit -f`), the run goes on, and at exit `eco-run` prints `eco-run: warning: ECO_RUN_JITDUMP: IO
failure on output stream: ...` and keeps the program's exit status. A run that ends by a signal or
by status 125 may lose the last records.

**gdb.** In builds whose `eco-run --verbose` prints `eco-run: JIT linker: jitlink` (Linux), each
unit is registered with the GDB JIT interface as it is linked, so `bt` names JIT functions. This
happens automatically when `eco-run` starts under a debugger, and with `ECO_RUN_DEBUGGER=1`;
`ECO_RUN_DEBUGGER=0` turns it off. "Under a debugger" means any tracer: `strace`, `ltrace`, `rr` and
ptrace-based sandboxes turn it on too, with its cost (a stop at each registration, and about 6 %
more peak memory); set `ECO_RUN_DEBUGGER=0` under them. To attach later with `gdb -p`, start `eco-run` with
`ECO_RUN_DEBUGGER=1`. In a lazy run gdb stops briefly at each registration, once per unit; if that
is too slow, add `--eager`.

    gdb -batch -ex run -ex bt --args eco-run -O0 main.mlir

**Signal 61 under a debugger.** Hot detection (`--tier=on`) is off when `eco-run` starts under a
tracer (`eco-run: tier: off (debugger)`), so a debugging session sees no sampling signals. A
debugger attached later to a run with `--tier=on` stops at every signal 61 unless told not to:

    (gdb)  handle SIG61 nostop noprint pass
    (lldb) process handle SIG61 -s false -p true -n false

Pass the signal on (`pass`, `-p true`): the sampler needs it, and without a handler signal 61 ends
the process.

## The lowering report

`eco-run --report-lowering` (or `ECO_RUN_REPORT_LOWERING=1`) prints a report on stderr when the
program ends (units are compiled during the run); `ECO_LOWERING_STATS_CSV=<file>` writes it as CSV
too. Besides the time of each phase, summed over all units, it has 23 rows starting `eco-run: `:

| row | what it counts |
|---|---|
| `eco-run: process start to guest main` | time until the program's `main` starts |
| `eco-run: process start to exit report` | time until the report |
| `eco-run: units`, `functions`, `ops` | the program's units, functions and MLIR operations |
| `eco-run: units lowered before main`, `after main` | units compiled before and after `main` started (with their time) |
| `eco-run: functions lowered before main`, `after main` | the same in functions |
| `eco-run: ops lowered before main`, `after main` | the same in operations |
| `eco-run: lazy pauses`, `lazy pauses before main`, `longest lazy pause` | the waits for a unit, their total and the longest |
| `eco-run: lazy` | 1 when lazy lowering was on |
| `eco-run: compile threads` | the compile threads |
| `eco-run: speculation` | 1 when speculation was on |
| `eco-run: speculative units lowered`, `used`, `unused` | units compiled ahead, and how many of them the program then called |
| `eco-run: speculation exit wait` | the wait at exit for speculative jobs to stop |
| `eco-run: tiering` | 1 when tiering was running at `main` (`--tier=on`) |
| `eco-run: tier samples` | the sampling signals taken, with the CPU time they stand for |
| `eco-run: tier-up units` | the units compiled again at `-O2` and switched, with the time their compiling and linking took (summed over the threads that did it) |
| `eco-run: tier-up units abandoned` | the units that stayed at their first code because the second compilation or link failed |
| `eco-run: tier exit wait` | the wait at exit for tier work to stop |

These rows are totals, not phases: they show `-` instead of a percentage and are not part of the
percentage base. `--eager` (every unit before `main`: the pause rows are 0), `--jit-threads`,
`--speculate`/`ECO_RUN_SPECULATE` (with `off` the speculation rows are 0) and
`ECO_JIT_UNIT_MAX_OPS` (more, smaller units: more pauses) change what they show.
`ECO_RUN_UNIT_LOG` gives the same quantities per unit.

## Platform support

| | Linux x86-64 (static musl bundle, deb, glibc build) | macOS arm64 | Windows |
|---|---|---|---|
| `eco run` | yes | yes | yes, not verified, **with the known defect below**; a build with `ECO_RUN_WINDOWS=OFF` prints `eco run is not supported on Windows yet` and exits 1 |
| lazy lowering | yes, the default | no: eager until the lazy engine's Mac check passes | no: always eager |
| object cache | yes | yes | no |
| crash report | yes | yes | no |
| perf map | yes | the file only (no perf) | no |
| jitdump, gdb names | only in builds whose `eco-run --verbose` says `JIT linker: jitlink` | no | no |
| `eco-run` in the bundle | `bin/eco-run` | `bin/eco-run` | `bin\eco-run.exe` |

> **Warning (Windows)**
>
> On Windows, JIT code registers no unwind data, so the garbage collector's stack walk sees only
> the innermost JIT frame and can miss roots in deeper frames. A program run with `eco run` on
> Windows can therefore corrupt its heap during a garbage collection. Until this is fixed, use
> `eco make` and run the executable for anything that matters on Windows.

## Limits

- Windows: the known defect above (no unwind data for JIT code); no crash report, perf map or
  debugger support.
- macOS: the bundle is ad-hoc signed without the hardened runtime. Notarising it later needs an
  entitlement for JIT memory (`com.apple.security.cs.allow-unsigned-executable-memory`, likely);
  this is not verified yet.

## `eco-run` as a tool

    eco-run [options] <program.mlir> [-- guest-arg ...]

`eco-run` runs a whole-program eco MLIR file (text or bytecode), as `eco make --output=x.mlir`
writes it. Its options:

| option | meaning |
|---|---|
| `-O0` .. `-O3` | the level every unit is compiled at (default 0, as `eco`'s dev mode) |
| `--optimize` | the same as `-O2`, as `eco`'s optimized mode; of `--optimize` and `-O<n>`, the later wins. The level only: it does not change the front-end mode the MLIR was built in, and does not refuse `Debug` |
| `--jit-threads=<n>` | compile threads, 0..256; 0 = the available CPUs, at most 8 (default 0) |
| `--eager` | compile and link every unit before `main` |
| `--speculate=off\|plan\|refs` | the speculation policy (default `refs`) |
| `--tier=off\|on` | compile hot units again at `-O2` while the program runs (default `off`; see "Tiering") |
| `--program-name=<s>` | the program's `argv[0]` (default: the input file's name without extension) |
| `--cache-dir=<dir>` | keep and reuse compiled units in `<dir>` |
| `--no-cache` | no object cache (of `--cache-dir` and `--no-cache`, the later wins) |
| `--delete-input` | delete the MLIR file right after it has been read |
| `--ready-file=<path>` | write `ready` there just before `main`, and `failed` if a later unit fails |
| `--report-lowering` | the lowering report at exit |
| `--verbose` | progress lines `eco-run: ...` on stderr |
| `--version` | the version, the same as `eco --version` with `eco-run ` in front |
| `--help`, `-h` | the usage text, with the environment variables |

`--jit-threads` replaces the removed `--split=<n>` and `--parallel-opt=<n>`. Values are given only
as `--name=value`; the last occurrence of an option wins (for the level, `--optimize` counts as
`-O2`, so `--optimize -O1` is `-O1` and `-O1 --optimize` is `-O2`); `-` as the input is refused. Without
`--verbose` or a report, `eco-run` prints nothing of its own on stdout or stderr.
