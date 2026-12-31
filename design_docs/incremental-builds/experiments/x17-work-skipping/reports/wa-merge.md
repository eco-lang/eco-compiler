# wa-merge: do the four prototypes add up?
P machine, one run each.
## A so far (M)
One tree with t5 + t8 + t1 (`src-A`), compiler `m1`. `nl-e1` everything on: 9.20 s against 19.88 s full with the same binary; bundle right. No edit: 0.56 s.
All 27 edits with everything on give today's bundle (`a2.out`). 22 skipped with cache hits, 2 ended at check 1 or 2 where noted, `x12-e4` gave up (limit of units) and was built in full.
Baseline before the correctness fixes (M): 8 of 86 small programs wrong (2 more gave up), 3 of 40 random ones wrong.
## C (M): fixes ported (`src-m`, compiler `m2`)
86 of 86 small programs right (m1: 8 wrong, 2 gave up); t9 27 of 27, `test/relations` both ways all right; random programs 0..419: 418 right, seeds 293 and 294 failed at first because the package cache changed under them; run again with frozen packages both are right, so 420 of 420; 60 random chains x 6 edits with write-back: 360 of 360 right.
Chains changing 1 to 4 functions and the callers at once (multi): 57 whole chains x 8 steps all right (the run was cut by a time limit; 3 more were under way without a failure). 18 chains x 20 steps: 360 of 360 right.
**Reference (M):** `/work/compiler/src` was rebased today. A compiler built from it at 21:50 makes another program (538 units, base md5 `2024cba491df`), so it is no reference. All md5s and times here are against the source of before the rebase (base md5 `25bdda214fc1`): `ref.txt`, and `m1` with all switches off, which gives the same md5s. `src-m` is built on that older source too. No timing here may be compared with a build of the rebased source.

**Isolation:** the shared package home was written by two compiler generations and the local packages were rebased at 21:37. The runs `a-*` (task A) ended before that and none recompiled all modules, so they stand. Everything measured later uses `p/home`, a frozen copy of the local packages (`pkgs/`) and new bases.

## B. Times (M, one run each, quiet lock, no other work of this track; P machine)
Full = `m1` with all switches off, the same code as the source of before the rebase plus timer lines. All bundles have the md5 of the full build.

| Edit | Full, s | Merged, before the fixes (`m1`) | Merged, with the fixes (`m3`) | Specs redone / worked on (`m3`) |
|---|---|---|---|---|
| no edit | 19.65 | 0.61 | 0.62 | ends at check 1 |
| `nl-e1` | 19.73 | 9.47 | 9.62 | 142 / 2,043 |
| `nl-e3` | 19.95 | 9.32 | 9.04 | 10 / 996 |
| `x13-e9` | 21.13 | 9.64 | 9.91 | 72 / 4,960 |
| `nl-e5` | 20.32 | 10.59 | 10.48 | 650 / 6,279 |
| `x13-e4` | 24.49 | 15.83 | 15.91 | 803 / 13,699 |
| `x13-e5` | 21.66 | 13.81 | 13.53 | 2,911 / 24,076 |
| `x12-e4` | 45.64 | 44.05 (gave up, built in full) | 43.98 (gave up, built in full) | - |
| `x12-e4`, never give up | 45.64 | 44.12 | 44.10 | 22,840 / 37,590 |

The fixes cost nothing that can be seen in the wall time; the timer lines of `nl-e1` say about 0.13 s (settle 0.04, start +0.08; M).

## B2. Where `nl-e1` still spends its time, everything on (compiler `m3`, run `b3-nl-e1-all`, 9.6 s; M; one run)

"Whole program" is what the phase still goes over (R, and `../t1-load/REPORT.md` section 2). The edit itself: 1 module, 6 new specs, 3 units with 142 specs.

| Phase | s | What it still does over the whole program |
|---|---|---|
| **State file: load, five steps** | **2.36** | |
| - cut and decode | 0.52 | makes Elm values of all 411 sections (3 change) |
| - rows | 0.73 | puts all 570,000 type rows into the type table |
| - file specs | 0.81 | enters all 55,600 specs in the registry |
| - checks | 0.22 | tests the reads of every spec's record |
| - outside keys | 0.08 | keys of specs of other sections |
| Work loop | 0.62 | installs all specs and decodes every node; translates about 6 |
| Fast registry passes, "reachable" to "symbols" | 0.75 | lists and tables for all specs; member origins 0.15, record lists 0.11 |
| State file: write | 0.18 | copies 22.5 MB, 3 sections are new |
| Checks after it (arity, Dynamic) | 0.11 | every node |
| Setup and signature inference | 0.36 | tables over all definitions |
| **Skipping: start** | **0.77** | choices: decide 0.34 decides about every constructor type; graph 0.20 walks all nodes (lambda homes, call graph, origins); names 0.08 all specs; index 0.08 decodes 3.6 MB |
| **Skipping: round** | **0.71** | rewrite 0.26 walks the array of all nodes and the table of all types (2,043 nodes are rewritten); member index 0.08, annotate 0.08, live 0.08 |
| Typed graph load | 0.91 | decodes the definitions of all modules and packages |
| Pre-mono passes | 0.50 | four rewrites of the whole graph |
| Id assignment | 0.43 | numbers all type variables, walks all bodies |
| Cache replay | 0.34 | registers the types of all 582 records |
| Cache lookup | 0.29 | reads all records and fragments (31 MB); all go into the one output file |
| Trailer | 0.24 | makes all 12,043 type descriptors |
| Dependency check | 0.20 | file times of everything |
| Parse, check, build | 0.17 | the changed module only |
| Not in a phase | 0.38 | not looked into; the hash of all inputs (0.18, end-early check 1) and the sweep of the cache (0.14) are probably in it (E) |

Grouped: **monomorphization 4.5 s, front of the program graph (load, ids, pre-mono) 1.84 s, skipping 1.5 s, output 0.95 s**, rest 0.75 s.
Next, by size: (1) the state file and the loop, 3.0 s: sections that no pass asks for must stay bytes; (2) load, ids and pre-mono per module, 1.8 s; (3) inside skipping, 0.8 s of the 1.5 s (decide, rewrite, graph) can be cut by keeping their tables in the index (E); (4) replay, lookup and trailer, 0.87 s, need an output that is not one file, or stored descriptors (E).

## D. Chain with write-back (`m3`, `test.pm` 196: never give up; M)
Edits on top of each other, each bundle against a full build of the same source (started from the base caches).

| Step | Skipping, s | Full, s | Bundle |
|---|---|---|---|
| `nl-e1` | 9.50 | 19.75 | right |
| + `nl-e3` | 9.44 | 19.90 | right |
| + `x13-e9` | 10.05 | 19.50 | right |
| + `x13-e5` | 15.40 | 26.38 | right |
| + `x12-e4` | 56.75 | 57.03 | right |
| `x12-e4` taken back | 53.15 | 26.16 | right |
| no edit | 0.55 | 26.12 | right |

The "full" time of the revert is not a fair pair: it starts from the base caches, which still hold the old fragments, and the chain has written over them. Writing back costs 0.1 s for a small edit, 0.5 s for `x13-e5`, 4.7 s for `x12-e4`.
A clean build of the end gives the same bundle. Its facts against those of the chain (`facts.py`): the 550 units (keys, who asks, members, names), 54,458 specs, all members, choices, types, buckets are equal. Leftovers in the chain, not wrong: 1,157 members and 431 decision rows of specs that are gone.
**One real gap found:** of 1,176 hoisted constants, one lost one of its 14 users in the `x12-e4` step. The user reaches it through a second constant that lives in a unit not made again. No wrong bundle came of it. Fixed in `src-m` (`laterNow`), compiler `m4`; check below.

## C2. All 27 edits again after the fixes (`m3`, M)
All 27 bundles are right (`E.out`). 23 skipped, 3 ended early (`x13-e1` at check 1 in 0.53 s, `x12-e6` 5.60 s and `x12-e9` 9.64 s at check 2), `x12-e4` gave up at the default limit and is right too when it may not give up. With the end-early checks off `none`, `x12-e6`, `x12-e9` skip as well and are right (8.40, 8.30, 12.31 s). The other edits take 9.0 to 11.0 s. `bucket8` (a module goes from one bucket to two) is right without giving up: 9.99 s against 19.51 s.

## E. Clean build (`m3`, M, one run each)
Switches off 93.4 s, with facts 117.9 s: **24.5 s more, far over the 5 s that the plan allows.** Much of it is the prototype: it runs the late passes a second time (7.2 s) and the slices too (2.4 s). Making the facts themselves takes 7.0 s (9.4 less 2.4, from the timer line of `b3-base-base`). So a real version would cost about 7 s (E) unless the facts are gathered while the passes run; the rest of the 24.5 s, about 8 s, I have not explained (memory goes from 5.5 to 8.0 GB, so collection is likely, E).

## What does not work or is not done
- `load` 2, 8, 16 (t1's shared table) cannot be used with the fast registry passes: the stored names stay empty.
- The verify mode of the state file is taken out of the merged tree.
- `x12-e4`-sized edits gain nothing: 44 s against 45.6 s; taking such an edit back neither.
- After the end at check 2 the definitions file and the record of the inputs are not written, so the next build without an edit ends at check 2, not 1 (R).
- `late` leftovers: rows of dead members and decisions are never removed from the index; it is written anew after 7 changes, but keeps them.
- The random programs change function bodies (and, in the "multi" chains, what `main` uses); types and signatures are changed only by the fixed cases.
- No compiler test suite was run. The shipped source of `/work` is newer (rebased) than this tree.

## D2. The last compiler, `m4` (hoisted-constant fix; M)
- Chain `x12-e4`, taken back, `nl-e1`, with write-back: all three bundles right. **Now all 1,176 hoisted constants have the users of a clean build.** The other differences from the base facts are those of `nl-e1` itself and leftovers.
- 30 random chains x 6 edits: 180 of 180 right; 40 more random programs right; about 80 of the 86 small programs run before a time limit, none wrong.
- The 27 edits and the time table are from `m3`, not repeated with `m4`; `m4` differs from it only in the user lists of hoisted constants.
- Times of this chain are **disturbed** and carry no conclusion: my own small programs ran beside the first steps, and another track's compile ran beside the full build of step 2.
- A last comparison (`g4`) was dropped to free the lock; the one above answers it.
