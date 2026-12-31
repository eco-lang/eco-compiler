# xa-rebase: the skipping prototype on the rebased compiler source

P machine, one run per time. Marks: **M** measured, **R** read in the code, **E** estimated. Source of `/work` copied about 23:03 on 2026-12-28 (last change there 21:50; compared again at 00:41 on 12-29: no difference). Final compiler: `p/bin/x4`, built from `p/src`. Times here must not be compared with those of `wa-merge` (other source, other program).

## Asked
Port the merged prototype to the rebased source; say which workarounds the rebase makes unnecessary; measure everything again; report what broke.

## Result
1. **The prototype works on the rebased source (M).** With the switches off, and with everything on, all 27 edits give the md5 of `$BOOT_ECO`'s full build. With everything on, 24 edits skip, `x13-e1` ends early at check 1, `x12-e6`, `x12-e9` at check 2, and none gives up. (`x12-e4` skips in one round at the default limit.)
2. **A small edit takes about 10 s against 19 to 22 s; no edit 0.6 s (M).** `x12-e4` 37.8 s against 43.2 s.
3. **The R29 cure removes the "witness" trick completely; the R42 cure does not remove the member table, but makes it simpler, and adds two walks over the whole program (0.15 s, M).**
4. **The rebase broke five assumptions of the prototype** (section C). Each is fixed. One more was found by a new test: a spec can get another name although its stored record is good (C6).
5. **An optimized build keeps no caches by default now.** All runs here had `"incremental": true` in the config file (neither `--incremental=on` nor `ECO_INCREMENTAL=1`), the "full" ones too.

## A. Correctness (M)

| Test | Compiler | Result |
|---|---|---|
| 27 edits + no edit, everything on | x4 | 28 of 28 right against `$BOOT_ECO` (`T1..T4.out`) |
| the same, switches off | x4 | 28 of 28 right (`O1..O4.out`), clean base right too |
| `x12-e4` with "never give up" | x4 | right |
| chain with write-back `nl-e1`, `x13-e9`, `x12-e4`, `x12-e4` taken back, no edit | x4 | 5 of 5 right (`C1.out`) |
| 113 edited programs (57 of `test/relations`, 56 own), skipping alone | x4 | 113 of 113 right (`t-small.out`) |
| the same with the end-early switches and never give up | x4 | 113 of 113 right (`t-small196.out`) |
| `test/relations`, both directions (`t9/pmrel.py`) | x4 | 114 of 114 right (`t-rel.out`) |
| random programs 2000-2249 | x4 | 250 of 250 right |
| random programs 3000-3149, edits also change imports, everything on | x4 | 139 skipped and right; 11 did not skip because they ended early at check 2, their bundles are right too |
| 30 random chains x 6 edits, write-back | x4 | 180 of 180 right |
| 30 more, several changes at once, imports too | x4 | 180 of 180 right |
| random programs 1-300 and 1000-1199, chains 1-30 and 100-129 | x1 (first port) | 500 of 500 and 360 of 360 right |
| x1's full builds of the small edited programs against `$BOOT_ECO`'s | x1 | 112 of 112 the same |

"Right" in the small tests means: same bundle as a full build of my own compiler, and the build did skip (no NOSKIP, no give-up).
Each workload run shows its counters: units hit and missed, rounds, specs redone. No warm run compiled 3xx modules.

## B. Times

### B1. Table (M, one run each)
"Full" twice: `x4` with all switches off from its own base, and `$BOOT_ECO`. My small tests stood still in both; other tracks may have run small programs without the lock. The two full columns differ by up to 5 s (`x13-e5`), so **read the full times as +-3 s**.

| Edit | Full `x4`, s | Full `$BOOT_ECO`, s | Everything on, s | Specs redone / worked on |
|---|---|---|---|---|
| no edit | 21.06 | 20.54 | 0.59 | ends at check 1 |
| `nl-e1` | 21.42 | 21.79 | 10.09 | 96 / 6,938 |
| `nl-e3` | 22.56 | 21.56 | 9.88 | 92 / 6,680 |
| `x13-e9` | 21.59 | 18.98 | 10.55 | 85 / 9,463 (2 rounds) |
| `nl-e5` | 22.64 | 22.32 | 10.92 | 657 / 11,907 |
| `x13-e4` | 28.08 | 24.07 | 16.33 | 1,363 / 14,742 |
| `x13-e5` | 26.56 | 21.25 | 13.64 | 2,376 / 22,069 |
| `x12-e4` | 43.16 | 43.53 | 37.75 | 8,512 / 21,467 |
| `x12-e4`, never give up | 43.16 | 43.53 | 37.35 | the same |

`nl-e5` and `x13-e4` were run a second time (`R1.out`): in the first run (12.31 and 16.90 s) my small tests ran beside them by mistake.
The other 19 edits, everything on: 9.6 to 11.4 s; ends at check 2: 5.9 s (`x12-e6`), 9.8 s (`x12-e9`).

Chain with write-back (`C1.out`): 10.08 / 10.83 / 38.16 / 36.85 / 0.50 s against full 19.35 / 19.68 / 42.31 / 19.22 / 19.54 s. **Taking `x12-e4` back costs 36.9 s**; the full build there starts from the base caches, which still hold the old fragments, so it is not a fair pair.

### B2. Clean build (M)
Switches off 100.45 s, with facts 106.68 s: 6.2 s more. **Do not take that as the cost.** The timer lines say the facts add about 14.1 s (phase "not in a phase" 14.3 s against 0.2 s); other phases were 8 s faster in that run, which is chance. Of the 14.1 s, 4.0 s are the late passes run a second time, and 7.2 s are the facts, of which 2.2 s are the slices made a second time; 2.9 s are not explained. A real version that gathers the facts while the passes run: about 5 s (E). Memory 7.6 against 5.5 GB.

### B3. Where `nl-e1` spends its 10.0 s (M, `p/log/t-nl-e1-all.log`)

| Phase | s | What it still does over the whole program (R) |
|---|---|---|
| **State file: load, five steps** | **2.26** | cut and decode 0.51, rows 0.70 (570,000 rows), file specs 0.76 (55,557), checks 0.21, outside keys 0.08 |
| Work loop | 0.65 | installs all specs; translates 6 |
| **Fast registry passes** | **1.40** | "symbols" 0.40, record lists 0.20, assemble 0.17, member origins 0.15, reachable 0.09, rest 0.38 |
| State file: write | 0.20 | copies 22.5 MB, 3 sections new |
| Checks after it (arity, Dynamic, kernels) | 0.14 | every node; `checkNatives` with the managers 0.03 |
| Setup, signature inference | 0.30 | all definitions |
| **Skipping: start** | **0.64** | graph 0.16, names 0.12, choices 0.09, index 0.09, **homes: `markComplete` 0.08 + plan 0.07 (new)** |
| **Skipping: round** | **0.90** | rewrite 0.31, stamp 0.10, annotate 0.09, tables 0.09, member index 0.05 |
| Typed graph load | 0.83 | definitions of all modules |
| Pre-mono passes | 0.47 | four rewrites of the whole graph |
| Id assignment | 0.37 | all type variables |
| Cache replay | 0.36 | types of all records |
| Cache lookup | 0.33 | reads all records and fragments |
| Trailer | 0.23 | 12,050 type descriptors |
| Dependency check | 0.18 | file times |
| Parse, check, build | 0.15 | the changed module |
| Other MLIR steps, census | 0.12 | |
| Not in a phase | 0.42 | hash of all inputs 0.19, sweep 0.13 are probably in it (E) |

By groups: monomorphization 5.1 s, front of the graph 1.7 s, skipping 1.5 s, output 1.0 s.
"Symbols" 0.40 s is probably mostly `MemberNames.unitModulesOf` (E): the module of each unit now also depends on the import graph. It is the first thing to make incremental.
An edit works on 6,900 specs to redo 96. I did not look into which rule of the ring brings them in.

## C. What the rebase changed, and what I did

| # | Rebased source | What broke | Fix in `p/src` |
|---|---|---|---|
| 1 | `MonoOpt/RepresentationChoice.elm:85` `choose` takes types and constructor shapes only (R29) | nothing: the stored witnesses have no use | removed; `choose` is called as it is |
| 2 | `RepresentationChoice.elm:159` `conflicts`, called at `Pipeline/Steps.elm:661`: an error if a value has two forms | skipping would not report it | `Partial.twoForms`: asks for the fresh specs, or for all if a stored decision changed; on a hit gives up, and the full build reports |
| 3 | `MonoOpt/LambdaHome.elm:243` `settle`: one home per lambda, new specs `<def>_std` after the end of the graph (R42) | the inliner on a part of the program would choose homes from that part | `LambdaHome.planOf` on the whole program before the passes, `restandard` for the worked part, `Steps.inlineGiven` |
| 4 | `Monomorphize/Solver/MemberNames.elm:1225` `unitModulesOf`: a spec's module depends on names in its type and on the imports | an edit of imports alone can move an unchanged spec to another unit; end-early check 2 would have been wrong | set `resited` in `Partial`: both units are redone. `Monomorphize.unionsOf` also hashes the imports |
| 5 | `MemberNames.elm:725` `instanceToken` uses the declared type; `IR/Typed/FreeLocals.elm:392` `lambdaSites` the place of the lambda | a stored name hash can be old although the record of its spec holds | `Monomorphize.changedOf` + `SpecState.staleRows`: hashes that rest on changed definitions are made again |
| 6 | the same | such a spec has a name the index does not know, and was not redone. Found with a new test (`annot-member`: an annotation becomes narrower) | `Partial.unknownIn`: a spec whose name the index lacks counts as fresh. In `x12-e4` that is 22 specs, in `nl-e2` one, in the others none (M) |
| 7 | `lambdaPlaces` in the registry (`IR/Mono.elm:3406`) | closure symbols depend on it | in what a unit shows to others (`Partial.offersOf`); `fastFinish` fills it |
| 8 | `Config.elm:1046`: `incremental` off by default when optimizing | my port still wrote facts with it off (found by a test) | the switches count only with it on (`Generate.elm`, `writeMonoMlirStreamingBytecode`) |

With `incremental` off a build with all skipping switches on is now an ordinary full build: right bundle, no facts, no fragments; only `d.dat`, `i.dat`, `o.dat` (M, small program, x4).
Item 6: without the rule (compiler x3) the test program and all 27 edits (compiler x1) were right too, so other rules reached these specs (E). It closes a gap; I have no program that failed without it.

Also carried over from `wa-merge`: the users of hoisted constants (`laterNow`) and `withoutOrigin` (it was already in my copy). A fault of `wa-merge` found by reading: after a give-up with write-back the stored custom types were empty for whole sections; `Partial.customsIn` reads the nodes then (R, no test).

## D. Which workarounds are still needed

| Workaround | Now | Mark |
|---|---|---|
| Witnesses for the choice of forms (`t5-stage3`) | **removed**: stored rows, counts, fallbacks and the "all nodes" case. The choice over the whole program costs 0.09 s | M (tests), R |
| Member table | **still needed**: `$cap` bodies, their symbols and layout groups still depend on all specs that hold the lambda. **Simpler**: one home per lambda, no owner numbers, no list of donors. 33,982 rows; 10,660 members have no home and are never stamped; only 2 have users outside the home | M (counts), R |
| Homes as a whole-program decision | **new**, needed by the R42 cure: 0.15 s in each build. Could be kept per lambda in the index (E) | M |
| `lambda homes`, blocked members | only 2 blocked members on the workload; the rule stays | M |
| Give up above a limit | still there, not reached by any of the 27 edits | M |
| `rehomed`, `resited`, `unknownIn` | **new** rules (C3, C4, C6). All three count 0 in `nl-e1` | M |

`Partial.elm` + `Parts.elm`: 3,587 lines, 3,714 in `wa-merge`. No whole-program input of the R29 kind is left. The homes of R42 are one: small, but not gone.

## E. From prototype to production

| Part | Lines changed | Sound as it stands | Hack, to be done again | Needs |
|---|---|---|---|---|
| Facts and rounds (`Partial`, `Parts`) | about 3,570 new | the rules and their order | files without a version; names of 64 bits without a check for collisions; facts made by running the passes twice; `PM` debug lines | a version and the compiler's hash in each file; facts gathered in the passes; a check mode that compares with a full build; invariants for "what a unit shows to others" |
| Homes (`LambdaHome`) | +126 | `planOf`, `restandard` | `settle` and `planOf` do the same work twice in the code | one function for both; tests of `_std` specs under edits |
| Member index (`AbiCloning`) | +152 -47 | split of index and stamping | | unit tests of `indexAndOthers` |
| Settled choices (`Decide`, `StructReturn`, `ParamSplit`, `ConstThunks`) | 529 new, +106 | yes | | an invariant: the choice of a spec depends on itself and on what it calls |
| Inliner, late passes (`InlineSimplify`, `GlobalOptimize`, `Steps`, `StageDump`) | +74 | given call graph and homes | `if True then` at `InlineSimplify.elm:2323` | clean up |
| Fast registry passes (`Monomorphize`, `MemberNames`, `Prune`) | +1,142 -253 | `changedOf`, `unionsOf` | steps written twice (`fast*`); switched by `loopSample` | one code path; the check mode of the state file back |
| State file (`SpecState`) | +1,080 -24 | version 8, `staleRows` | bits 2, 8, 16 of `load` do not work | take them out |
| Skipping in the back end (`Backend`, `Slices`, `Units`, `HashedSpine`) | +137 -15 | replay by stored key | fixed text `"pm-prototype"` in place of the compiler's hash (`Slices.elm:144`); crash if a cache entry is missing (`streamSkip`) | the hash; a full build in place of the crash |
| End early (`Generate`, `Details`, `File`) | +350 -23 | both checks | `"CUTOFF"` as an error text; probes | a proper result type |
| `RegDump`, `test.pm`, `test.load` | 318 new, +5 | - | all | delete; use `incremental` |

## F. Proposed changes to the plan
1. Drop the witnesses and the open question about R29. Keep the homes of R42 as a small whole-program step.
2. Add to the keys: module of a unit (`unitModules`), place of a lambda, declared type of a function, imports.
3. A record that holds does not mean that the spec's name holds. Compare names with the index.
4. Bind skipping to `incremental`, not to a new switch.
5. Next for speed: the state file and registry passes (4.5 s of 10 s), then the front of the graph (1.7 s).

## G. Not verified
- No CMake gate and no compiler test suite was run. No build with `--debug`, the other monomorphizer, the JVM back end or the native lowering of a skipped bundle.
- The error of C2 was never triggered in a test; nor error messages in general after a give-up.
- `annot-member` is the only test of a changed annotation of a shared function; fuzz programs change bodies and imports, not types.
- The facts after a chain were not compared with those of a clean build (`facts.py` is not adapted to the new formats).
- `customsIn` after a give-up with write-back; damaged or missing cache files; two builds at once; collisions of 64-bit names.
- Why an edit works on 6,900 specs; 2.9 s of the clean build.
- Other machines, other large programs.
- The tests of the table in A marked x1 were not repeated with x4.
