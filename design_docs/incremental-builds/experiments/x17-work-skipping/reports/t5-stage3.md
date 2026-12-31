# t5-stage3: the fixed costs of the skipping prototype

Machine for every number: **P machine** (Xeon 6521P container, 24 CPUs, 15 GB). One run each; differences under
about 0.3 s are noise. Marks: **M** measured, **R** read in the code, **E** estimated.

## Question

Can the fixed costs of the skipping prototype be removed, so that a build after the small edit `nl-e1` saves the 4 s
the plan demands of stage 3, and more? Can it give up cheaply on wide edits?

## Short answer

Yes. The final compiler (v4) builds `nl-e1` in **12.60 s against 20.56 s** for the full build (M; full build made with v3, whose code
without skipping is the same): it saves **8.0 s**, the unchanged prototype saved 4.2 s (19.91 -> 15.74). With writing the facts back it takes 12.79 s.
Over the 27 edits every bundle is identical to the full build's; 26 edits save 5.8 to 8.0 s. `x12-e4` saves nothing
(45.40 against 45.68 s without giving up).

Giving up costs 0.15 s at the first check. But giving up is mostly the wrong choice: `x13-e5`, which the old prototype lost on, saves
6 s when it goes on, and a build that gives up leaves the stored facts out of date, so that the *next* small edit is slow too (20.28 s, M).

One bug that the old prototype had too was found and fixed: `x12-e4` gave a wrong bundle (below).

## What the skipping build of `nl-e1` spends its time on (unchanged prototype)

M, from `log/b0-nl-e1-0.log` and `log/b0-nl-e1-4.log`; the lines inside monomorphization from `log/v2-nl-e1-4.log`
(that phase was not changed).

| phase | full | skipping |
|---|---|---|
| dependency check; parse, check, build | 0.32 | 0.31 |
| typed graph load | 0.81 | 0.82 |
| id assignment; pre-mono passes | 0.82 | 0.82 |
| monomorphization | 7.7 | 7.8 |
| – state file load 2.4, work loop 1.2, contributions 1.0, prune 0.68, naming 0.57, settling 0.63, merge 0.33, setup 0.19, assembling 0.18, checks 0.13, state write 0.13, signatures 0.12 | | |
| representation | 2.3 | – |
| inlining and simplification | 1.1 | – |
| global optimization (skipping: the skipping itself) | 2.7 | 4.6 |
| census | 0.14 | 0.01 |
| MLIR code generation | 3.7 | 1.1 |
| – slices 2.2 / 0.03, cache lookup 0.41 / 0.39, cache replay 0.34 / 0.36, trailer 0.24 / 0.23 | | |
| not in a phase | 0.23 | 0.17 |
| **total** | **19.8** | **15.6** |

The 4.6 s of the skipping itself: choices 1.22, type comparison 0.59, index lookup 0.14, index read 0.06, round 1 1.13,
round 2 1.50 (of these two: finding the askers by reading 547 parts 0.22 + 0.24, `rewrite` 0.25 + 0.28, inliner
0.15 + 0.25, slices and offers 0.16 + 0.23, member index 0.09 + 0.15).

## What I changed, in order, and what each change saved (`nl-e1`, skipping, M)

| compiler | wall | the skipping itself | rounds | what changed |
|---|---|---|---|---|
| unchanged (`proto`) | 15.74 | 2.00 + 1.13 + 1.50 = 4.63 | 2 | |
| v1 | 14.47 | 1.45 + 0.90 + 1.16 = 3.50 | 2 | the index answers "who asks for this lambda, name or spec"; types are compared by the decisions, not by all parts' rows |
| v2 | 14.13 | 1.57 + 0.65 + 0.88 = 3.10 | 2 | the inliner's call graph is made once per build; summaries only of the parts worked on |
| v3 | **12.44** | 0.74 + 0.66 = 1.40 | **1** | the choices are made from the stored witnesses; a lambda is compared by what its askers use; the call graph is made only after the first check |
| v4 | 12.60 | 0.74 + 0.67 = 1.42 | 1 | correctness of `x12-e4`, faster writing back, other thresholds; no change meant for this time |
| full build, v3 | 20.56 | | | |

All bundles are identical to the full build's (md5 `0a748e24dc28`).

1. **Choices: 1.22 s -> 0.39 s.** (M) The choices depend only on the *set* of things that the specs give (which types
   meet, which types a kernel sees), not on who gives them. For each such thing the index holds up to three specs that give it
   ("witnesses"; 3,635 rows, about 2,200 specs in use) and whether there are more. A warm build takes the facts of the
   witnesses and of the new and changed specs only (0.046 s, was the bulk of 0.9 s), then runs the unchanged choosing code
   (0.34 s). If a thing has lost all its known witnesses and there were more, everything is computed as before. That
   happened only for `x12-e4` (and when it was taken back in the chain).
   *Dead end first:* in v1 and v2 it happened in every build. Cause: the store named specs after the late passes, where about
   10,500 specs that the inliner had made superfluous have no name any more, so later builds could not find them.
2. **Type comparison: 0.59 s -> 0.02 s** (M) when no choice and no declaration changed. The index holds a hash of the
   choice for each of 2,758 types and of 893 declarations. Only when one differs are the parts' type rows read: that
   happened in 1 of 27 edits (`nl-e5`, whose start takes 1.52 s instead of 0.7 s).
3. **Second round of `nl-e1`: gone** (M: 0.88 s in v2). The edit renamed the function that owns a lambda. The comparison of
   the lambda held the owner's name, so all who ask for it were done again. Now, with one group, only the layout of the closure and its flags are
   compared; a changed symbol touches only units whose code names the symbol. Two edits still need two rounds: `nl-e2`
   and `x13-e9`.
4. **Askers from the index: 0.22–0.24 s per round -> 0.001 s** (M). No part file is read for it.
5. **Giving up.** See below.
6. **Writing back: 0.06 s for `nl-e1`, 0.04 s for `nl-e3` and `x13-e9`, 3.8 s for `x12-e4`** (M, v4). The build writes the changed parts and
   appends one small file with the changed index rows (58 KB, 26 KB, 27 KB; the index is 3.2 MB; 1.5 MB for `x12-e4`).
   In v3 it took 0.36 s, and 247 s for `x12-e4`: a set was made again for each of the 36,242 lambdas. Fixed in v4.
7. **Other whole-program work.** Call graph once per build and summaries only for own specs: inliner 0.144 -> 0.026 s and slices with
   offers 0.160 -> 0.024 s in round 1 (M).

### Where the 1.40 s of v3 go (M, `log/v3-nl-e1-4.log`)

| s | what | could it go? |
|---|---|---|
| 0.34 | choosing the representations from the witnesses | E: only by storing the choices themselves and reusing them when nothing given to them changed |
| 0.25 | `rewrite`: mostly erasing wrappers in the types of all 55,600 specs (R; profile of v1: about 3/4 of it, M) | E: about 0.15 s, with a stored flag "this type does not change" |
| 0.18 | call graph, homes of lambdas | E: partly |
| 0.15 | index: decode, name the specs | |
| 0.27 | sole homes, member index, stamping, arities: go over all lambdas | E: about 0.1 s |
| 0.21 | the rest, the real work on 142 own and 2,020 looked-at specs | |

I did not do these: E, together 0.5–0.7 s, each below the noise of one run.

### Where a build of 12.5 s now goes

Monomorphization 7.7 s, loading the typed graphs 0.8, ids and pre-mono 0.8, code generation 1.0 (of it 0.67 looking up and copying
cached fragments), skipping 1.4, the rest 0.6. **Stage 3 has little left to give; the remaining time is stages before it.**

## Giving up (step 5)

M, one run each; v3, and v4 where it says so:

| edit | parts changed at first | specs worked on | full | gives up | does not give up |
|---|---|---|---|---|---|
| `x12-e4` | 147 | 37,590 | 45.68 | 45.51 (check takes 0.15 s) | 45.40 (v4), identical |
| `x13-e5` | 34 | 24,058 | 22.68 | 21.35 and 21.99 (0.83 s until it gives up; the choices, 0.4 s, are handed on) | **16.44**, identical |
| `x13-e4` | 15 | 13,688 | 24.34 | – | 18.56 (v4), identical |

v4's thresholds are 60 changed parts, and 30,000 specs looked at (of 55,600; summed over the rounds). With these only `x12-e4` gives up.
A round costs (M) 0.66 s for 2,000 specs looked at, 1.7 s for 13,700, 2.5 s for 24,000, 5.3 s for 37,600. The three passes and the slices
that it replaces cost 8.3 s for `nl-e1`. So one round over more than half of the program about breaks even, two do not.

**After giving up** (M, v3, `s4.out`): `x12-e4` gives up; then `nl-e1` on top gives up as well, because the facts are those of the
build before `x12-e4` (138 parts look changed): 20.28 s. This goes on until all facts are stored again. Not giving up leaves fresh facts (3.8 s to write).

### The wrong bundle of `x12-e4`

The old prototype's bundle differed, and so did v3's when told not to give up (`a5f9411f81cd` instead of `99f6aae564d0`). Three parts of
`elm/core:List` lacked the name of a lambda in a call (`Terminal_Make_settingsChomper_caf_…_lambda_2`). Cause: the lambda belongs to a constant that a late pass splits off
from a function. The constant's name contains a hash of its content, and the edit changed a type in it. The skipping build knew as "worked on" only
ordinary specs, so it believed the stored row, with the constant's old name, found no closure of that name and left the call plain. (The program would
probably have been correct but slower: E, not run.) Fix in v4: constants split off from worked-on specs count as worked on. Now identical. So it was a bug, not a limit of the method.
The first check of rule 6 would have hidden it.

## All 27 edits, v4

One run each (M). "full" is v3 with skipping off, on the same base caches layout; "skipping" is v4 with facts read, not written. "specs looked at" is the sum over the rounds.
Raw: `s3.out`, `s4.out`, `s5.out`.

| edit | full | skipping | saved | bundle | rounds | parts redone | own specs | specs looked at (sum) |
|---|---|---|---|---|---|---|---|---|
| `nl-e1` | 20.56 | 12.60 | 8.0 | identical | 1 | 3 | 142 | 2020 |
| `nl-e2` | 19.92 | 13.38 | 6.5 | identical | 2 | 4 | 265 | 6261 |
| `nl-e3` | 19.49 | 12.18 | 7.3 | identical | 1 | 1 | 10 | 984 |
| `nl-e4` | 20.05 | 14.12 | 5.9 | identical | 1 | 6 | 842 | 12118 |
| `nl-e5` | 19.83 | 13.70 | 6.1 | identical | 1 | 5 | 650 | 6257 |
| `nl-e6` | 19.97 | 12.43 | 7.5 | identical | 1 | 3 | 164 | 2739 |
| `x12-e1` | 19.82 | 12.78 | 7.0 | identical | 1 | 1 | 15 | 2501 |
| `x12-e2` | 20.30 | 12.30 | 8.0 | identical | 1 | 1 | 174 | 223 |
| `x12-e3` | 20.04 | 12.92 | 7.1 | identical | 1 | 3 | 660 | 3155 |
| `x12-e4` (never gives up) | 45.68 | 45.40 | 0.3 | identical | 1 | 147 | 22840 | 37590 |
| `x12-e4` | 45.68 | 46.62 | -0.9 | identical | gave up | 147 | - | - |
| `x12-e5` | 20.19 | 13.81 | 6.4 | identical | 1 | 1 | 174 | 1685 |
| `x12-e6` | 19.35 | 12.81 | 6.5 | identical | 1 | 0 | 0 | 6 |
| `x12-e7` | 19.83 | 13.13 | 6.7 | identical | 1 | 1 | 12 | 269 |
| `x12-e8` | 19.88 | 13.35 | 6.5 | identical | 1 | 1 | 39 | 2320 |
| `x12-e9` | 23.80 | 16.85 | 6.9 | identical | 1 | 0 | 0 | 6 |
| `x12-e10` | 19.77 | 13.26 | 6.5 | identical | 1 | 1 | 49 | 884 |
| `x13-e1` | 19.76 | 12.88 | 6.9 | identical | 1 | 0 | 0 | 6 |
| `x13-e2` | 19.59 | 13.40 | 6.2 | identical | 1 | 1 | 15 | 2501 |
| `x13-e3` | 19.46 | 12.30 | 7.2 | identical | 1 | 2 | 73 | 4934 |
| `x13-e4` | 24.34 | 18.56 | 5.8 | identical | 1 | 15 | 803 | 13688 |
| `x13-e5` | 22.68 | 16.71 | 6.0 | identical | 1 | 34 | 2911 | 24058 |
| `x13-e6` | 19.90 | 12.31 | 7.6 | identical | 1 | 2 | 71 | 5166 |
| `x13-e7` | 19.35 | 12.77 | 6.6 | identical | 1 | 2 | 244 | 4893 |
| `x13-e8` | 19.92 | 12.81 | 7.1 | identical | 1 | 1 | 150 | 1378 |
| `x13-e9` | 19.79 | 13.49 | 6.3 | identical | 2 | 2 | 72 | 5013 |
| `x13-e10` | 19.70 | 12.49 | 7.2 | identical | 1 | 3 | 119 | 2967 |
| `x13-e11` | 20.00 | 12.78 | 7.2 | identical | 1 | 1 | 18 | 1127 |


## Chain on the same caches (step 6)

M, writing back after each build. With v3 (`s3.out`) the first three were compared with a build of the same source **from no caches**; with v4
(`s5.out`, times below, never giving up) all five with a full build from the base caches:

| step | wall | rounds | bundle |
|---|---|---|---|
| `nl-e1` | 12.97 | 1 | identical, `0a748e24dc28` |
| + `nl-e3` | 14.04 | 1 | identical, `901c63c81548` |
| + `x13-e9` | 12.80 | 2 | identical, `9995721b1816` |
| + `x12-e4` | 52.27 | 1 | identical, `20bc7c08e5f7` |
| – `x12-e4` (taken back) | 46.30 | 1 | identical, `9995721b1816` |

## What does not work, or is not solved

* **A build that gives up leaves old facts.** (M, above) The plan must say what happens then: refresh the facts, or mark them invalid.
  Storing all facts costs 9.3 s in the prototype, of which 2.5 s is slicing a second time, which the code generator has already done; so about
  6.7 s (M for the parts, E for the sum in a real implementation). The largest: type rows 3.0 s, making the rows 1.9 s, what specs give 0.7 s,
  offers 0.7 s. The same is a cost of every full build, about 6 % of the 112 s clean build. Memory was not examined.
* The number of buckets a module is split into: if an edit changes it, the build gives up. No edit did this.
* A lambda that is "blocked" keeps no owners in the index; an edit that unblocks one is not noticed by those who ask for it. (R)
* The content of a hoisted constant that another unit uses is not compared; I know of no edit that breaks this, and did not prove it cannot happen. (R)
* The delta files are read one after the other and never merged into the index; with five of them decoding takes 0.11 s instead of 0.07 s (M).
* 64-bit hashes stand for names, types and choices; a collision would be silent.

## Changes proposed to the plan

1. Store in the index: per unit its askings (specs, lambdas, symbols named); per thing given to the choices up to three witnesses and "more";
   per type and declaration a hash of the choice. The part files are then read only for changed units.
2. Rule for representation choices: "the set of what is given decides". Recompute from witnesses; recompute all only when a thing has lost its known witnesses and had more.
3. Rule 4: compare a lambda with one closure group by layout and flags; treat a changed symbol as a change only for units whose code names it. With several groups keep the owners in the comparison.
4. Name specs before the late passes, including those that later vanish.
5. Rule 6: do not give up by the number of changed parts. Give up only when the specs looked at, summed over the rounds, pass about half of the program (30,000 of 55,600 here; derived from one program and two wide edits). It may be simpler never to give up: `x12-e4` then costs the same as a full build and keeps the facts fresh.
6. Say what a build that gives up does with the facts (above). This is now the largest open cost of stage 3.
7. Constants split off by late passes belong to the specs they come from, in the comparison of lambdas (the bug above).
8. The demand "4 s for `nl-e1`" can be raised to 7 s.

## Not verified

* One run per number. No compiler test suite was run; the check is the bundle of the 27 edits and the chain above.
* Only one program (the compiler itself).
* The full builds of the table were made with v3, not v4 (the changes between them are only in the skipping code: R).
* The chain with v4 was not compared with builds from no caches.
* Invariants under `mono.validate`, `repr.validate` were not run with the skipping build.

## Files

In this folder: `new_partial.elm` and `assemble.py` (make `src/Compiler/Pipeline/Partial.elm`), `src/`, `s1.sh`–`s5.sh` with `s1.out`–`s5.out`, `log/`.
Test bits `{ "test": { "pm": N } }`: 24 store, 4 skip, 68 skip and write back, +128 never give up, 0 full.

