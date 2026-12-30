# What part 05 achieved

Report on `plans/incremental-front-end-05-skip-global-phase.md`, steps M-1 to S16, 2026-12-26. All times are the compiler
compiling its own source from `.elm` to `.mlir`, optimized mode. They leave out `.mlir` to a native executable, which this
part does not change.

## In short

- After an edit, the front end takes **about 29 s instead of 56 s** (median of 27 edits: 29.0 s, from 25.2 to 51.9 s).
- The output is that of a build without the new caches, **byte for byte**, in every edit tried. Both caches are **on by default**.
- The goal, no global work at all for unchanged code, is **not reached**. The step meant to get closest, S15c, was built, was
  slower, and is not merged.

## Before and after

| Build | New caches off | On |
|---|---|---|
| After a one-function edit (nl-e1) | 56.2 s | 27.7 s |
| Median of the 27 edits | 56.3 s | 29.0 s |
| Slowest of the 27 (x12-e4) | 56.3 s | 51.9 s |
| First build, nothing cached | | about 15 s more than without them (S9's measurement) |

20 of the 27 edits take 31.4 s or less. The other seven take 37 to 52 s: they reach many modules or units. "Off" means that only
the two new caches are off; the older per-module caches are in use in both columns. An idle machine gives about 2 s less.

In development mode the small edit takes 21.2 s instead of 31.1 s, but an edit that reaches much of the program can be **about 5 s
slower** than without the caches: x12-e4 took 35.9 s against 31.4, and in the replay x12-e4 and x12-e6 took 38 s against 33. Two of
the six development-mode edits of the replay were such; the other four took 20 to 26 s.

## What was built

| Steps | What | Effect after a one-function edit |
|---|---|---|
| M-1, R1 to R3 | Monomorphization gives the same result in any work order | none by itself; the rest rests on it |
| S3, S4 (part 04) | Fragment cache: the MLIR of unchanged units is reused | 52.6 to 48.5 s |
| S5 to S7 | State file: unchanged specs are read, not translated again | to 30.0 s |
| S8 | Old cache entries are removed; 512 MB at most | |
| S9 | Definitions file: signatures are inferred only for modules the edit reaches | to 24.0 s |
| S10 to S14 | The passes after monomorphization decide from facts of one spec at a time | none by itself |
| S15b, S15c | Make only the specs an edit changes | **26.6 to 42.5 s: stopped** |
| S16 | Both caches on by default; the `incremental-build` gate | |

The times of the steps are from different days and compilers; compare them within a row only.

**Older faults found and fixed on the way:** text MLIR that did not parse, a miscompile in the `subst` engine, the wrong
function being called through a lambda set, and lambda sets of parameters read too early.

## Why S15c was stopped

It was correct: every one of 74 small edit builds, and both edits of the compiler tried with its last version, gave the output
of a clean build. But it has to go over a 42 MB file of facts and digests of every spec to find what it may skip. That costs
about 25 s, to avoid at most 9.5 s of work, and the time is spread evenly, so no single repair helps. A second try would need
facts and digests kept per module. S10 to S14 were its groundwork; they stay, since they change no output and cost about 1 s.

## How well it is tested

The full gate set passed on 2026-12-25 and 26: front-end tests, end-to-end tests, bootstrap, JVM, locality, read-set, both cache
gates, and the work-loop and order-shuffle gates in both modes and on the compiler. The descriptor gate first failed because it
compared garbage-collector statistics; that is repaired.

All 27 edits were also made alone, each compared with a clean build, and then a random sequence of edits on top of each other was
replayed: 12 steps in optimized mode, up to 11 edits in place at once, and 6 in development mode. Every output was equal.

**Not proven:** the caches are right if a unit's key names everything the unit depends on. The gates show that for the edits
tried. The planned test that changes each input of a key in turn (part 04, G8) was never run. If a wrong result is ever
suspected, `"verify"` for `names.unitCache` and `names.specState` checks every reuse, and `"off"` turns them off.

## What is left

1. **About 11 s that every edit pays:** numbering ids 4.0 s, reading and writing the state file 3.8 s, parsing and checking 2.0 s,
   loading the typed graph 0.9 s, passes before monomorphization 0.3 s. Not designed yet; the plan stays `partial` for it.
2. Edits that reach many units gain little, and in development mode can lose.
3. G8, above.
4. A native executable still needs the whole back end after this. Part 06 changes that for `eco run` only, not for `eco make`.
