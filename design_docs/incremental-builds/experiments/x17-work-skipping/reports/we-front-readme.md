# we-front: trees and switches (all prototypes, not to be kept as they are)

| Tree | What | Made from | By |
|---|---|---|---|
| `src/` | tasks 1 and 3 | today's `/work/compiler/src` | `patch1.py` .. `patch7.py`, with edits in place between and after them, so the tree itself is what counts, not the patches; new file `src/Compiler/Pipeline/Front.elm` |
| `a/src/` | task 2, instruments | `../wa-merge/src-A` (t5 + t8 + t1) | `a/patch.py`, `a/patch2.py` |
| `np/src` | task 4 | `../t2-keys/src-eco2`, unchanged | |

## Switches of `src/`: config `{ "test": { "front": N } }`, bits
- 1: load typed bodies on demand from the front file. Falls back to the whole load and prints `FRONT not used: <why>`.
- 2: print `FRONT <step> <ms>` lines.
- 4: look the pool of type descriptors up as one, and do not register the types of reused units when it is found.
- 0: today's path. The record of a unit has another layout than today's in both cases (its types are kept as bytes).

`f7.json` = everything, `f0.json` = off. A clean build with bit 1 writes the front file; a warm build needs one from the same binary.

## Switches of `a/src/` beside those of `wa-merge`
- skipping builds print `PM NEED <what> specs= sections= <home>:<count> ...`: in which sections the nodes lie that are read.
- `test.load` bit 512: probe. Makes an index of the state file, times reading it, then times loading only the sections named in `test.loopDump` (separated by commas) up to decoded nodes. The build then goes on as usual.

## Scripts
`run.sh` (as `kit/run.sh`, takes patches also from `edits/`), `s-np.sh`, `s-front.sh`, `s-need.sh`, `needstat.py` + `statesize.py` (which sections, how large).

`b.sh` (many runs under one hold of the lock, compared with `ref.txt`), `small.py <binary> <values of front> [cases]` (small programs and chains of three; reads `holes/cases.json` too), `s7.sh` (the last build and sweep).

## Versions of `src/`
- `src-v1/`: loads everything whole when a fact of a global changes. Has the error in `cheapGlobalCall`. Do not use.
- `src/` as it stands = binary `front5`: key of the descriptor pool = all type hashes, runtime types, layouts; users of a changed global are loaded whole too; both errors of the report cured. Results: `l7.out` (28 warm runs and a clean build), `small5.out` (136 small programs).
- `l1*.out`, `l3-v2.out`, `small4-front4-wrong.out`: earlier versions, WRONG on `holes/`.

## Traps
- All trees are from before the rebase of Dec 28. Give each its own `ECO_HOME` (`run.sh` uses `home/`).
- `test.loopDump` is also the name of a dump file: a long list of sections crashes the build.
- Binaries, caches and homes were deleted; `kit/build.sh <tree> <name>` builds again (needs the lock).
