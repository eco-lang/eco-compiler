# xd-fronttail: front per module, tail, and key without positions, in the skipping prototype on the rebased source

P machine, optimized mode, `"incremental": true`, one run per number. **M** measured, **R** read in the source, **E** estimated.
"Off" is the same binary with my bits off (skipping on), from caches made with my bits off. Final binary `p/bin/d4` = `p/src`.
`d3` is the same but for how piece 3 compares artefacts (section 4). `d1`, `d2`: earlier states.

## 1. Result

1. **All three pieces work together with skipping (M).** `nl-e1` **11.4 → 8.6 s** (`d4`); the first pair, on a quieter machine, 10.2 → 8.1 s (`d1`).
   The parts I changed save 1.4 s (front), 0.6 s (tail) and 0.2 s (checks of the state file).
2. **All 27 edits give the right bundle with everything on (M)**, and no warm build fell back to loading everything. 435 to 473 of 473 modules were never decoded.
3. **An edit of comments or blank lines now ends at check 1 (M):** `ws1` 6.8 → 0.8 s, `x12-e9` 10.6 → 3.6 s, of which about 3 s is compiling that module.
   `x13-e1` says nothing about piece 3: it ends at check 1 without it too, 0.6 s. Its edit does not change the artefact.
4. **The first form of piece 3 was wrong in cost:** no cost in a clean build, but +7.7 s in `x12-e4`. Found by this measurement, cured (section 4).
5. **The memory of `x12-e4` is explained (M):** it is where the last major collection falls, not something the front holds (section 5).
6. **A new check mode loads the front both ways and compares** 65,968 rows on the workload. It found one real difference (stale positions in stubs), now cured.

## 2. Times

### 2.1 Walls (M)

| Edit | Off, s | On, s | Binary | Front, off → on | Tail, off → on |
|---|---|---|---|---|---|
| no edit, no end-early checks | 9.09 | 7.43 (`d1`: 6.69) | d3 | 1.89 → 0.56 | 0.60 → 0.06 |
| `nl-e1` | 11.36 | **8.56** | d4 | 1.99 → 0.57 | 0.73 → 0.09 |
| `nl-e3` | 10.04 | 8.96 | d3 | 1.88 → 0.53 | 0.62 → 0.07 |
| `x13-e9` | 10.71 | 9.59 | d3 | 1.91 → 0.58 | 0.66 → 0.06 |
| `nl-e5` | 13.45 | 11.11 | d4 | 2.10 → 0.60 | 0.69 → 0.63 (new type: miss) |
| `x13-e4` | 18.54 | 16.91 | d3 | 2.12 → 0.66 | 0.64 → 0.09 |
| `x13-e5` | 15.75 | 13.84 | d3 | 2.09 → 0.73 | 0.71 → 0.07 |
| `x12-e4` | 44.33 | 39.91 | d4 | 2.91 → 0.85 | 0.66 → 0.56 (miss) |
| `x12-e9` (comment) | 10.60 | **3.61** | d4 | not run | not run |
| `ws1` (blank lines) | 6.79 | **0.80** | d4 | not run | not run |
| `x13-e1` (comment) | 0.61 | 0.80 | d3 / d4 | not run | not run |

- Front = typed graph load + ids + pre-mono passes + setup. Tail = trailer + cache replay. Trust these sums more than the walls.
- The off and on batches ran up to some minutes apart. In the `d3` on batch, steps that I did not touch were about 5 to 15 % slower than in the off batch.
  So the walls of `nl-e3`, `x13-e9` and "no edit" show less than was saved. Other tracks' small programs may have run beside mine.
- `nl-e1` was measured in several pairs because the binary changed, not to choose a number: `d1` 10.17 → 8.10, `d3` 10.15 → 8.29, `d4` 11.36 → 8.56.
- State file "load: checks" also fell, 0.25 → 0.07 s: hashes are taken from the stored facts.
- "Not in a phase" grows by 0.1 to 0.6 s. It is largest when facts change (`x13-e9`, `x13-e4`, `x13-e5`), probably writing the front file again (E).

The other 17 edits, on (`d3`, M): 8.7 to 10.4 s; `x12-e6` 4.8 s (ends at check 2). `xa-rebase` had 9.6 to 11.4 and 5.9 s, with another binary.

### 2.2 Clean build (M)

| | Off (`d3`) | On `d1` | On `d3` | On `d4` |
|---|---|---|---|---|
| Wall, s | 104.05 | 105.93 | 115.82 | 115.60 |
| Making and writing the front file, s | 0 | 1.8 | 2.8 | 2.8 |
| Work loop (not touched by the bits), s | 24.3 | 25.1 | 27.5 | 27.5 |
| Parse, check, build, s | 25.8 | 26.1 | 27.6 | 27.0 |

**The cost I can name is 1.8 to 2.8 s**, the front file: all artefacts are read and decoded a second time for it (R). In the two slow runs every other step was slower
too, by 5 to 13 %. I take that for the machine, but one run each does not prove it. Piece 3 costs nothing in a clean build (R: there is no old artefact to compare).

### 2.3 Chain with write-back (`d4`, M)

`nl-e1`, `x12-e9`, `x13-e9`, `x12-e4`, `x12-e4` taken back, no edit: 9.6 / 3.6 / 10.8 / 45.3 / 43.3 / 0.6 s against full builds of 24.4 / 28.6 / 28.7 / 52.7 / 28.6 / 28.5 s. 6 of 6 right (`D1.out`).

## 3. What the rebase meant for the front file (R)

| Rebased source | Meaning for the front |
|---|---|
| Typed graph format 9 → 11, `Let` has a `Grouping` | nothing in the design: stubs hold no bodies. The front file needs its own version, now `front 4` |
| `ModuleTypeEnv` has the imports | they are in the stub, and must be: `MemberNames.unitModulesOf` reads them for all modules |
| `TypedDebugValues` rewrites bare aliases of `Debug` | such nodes keep their body in the stub; tested by `debugcase.py` |
| **Names of specs use the *site* of each lambda** (holder, locals in scope with depth) **and its free locals**, for every lambda of the program | **the one real change.** A plain port would have read "no site" for each module not loaded and quietly used the fallback name. The front file now holds holder, site and free locals of each lambda |
| New passes | no new reader of bodies outside the loop; `DefFacts` and `ReadSet` are unchanged |

This would have been a third error of the kind "not loaded read as absent", after the two that `we-front` found.

## 4. Piece 3: why not "hash while encoding", and what is done instead

- **Not possible as asked (R):** an `Encoder` is opaque, so the positions cannot be cut out of it; a second stream means that every encoder of the typed graph carries two. It is possible in a rewrite, not as a small change.
- **Instead:** when a module is compiled *again*, its old artefact is still on disk. Both are compared without positions; if equal, a small file beside the artefact
  (`.ecotp`) names the first of the chain. It holds the hash of the artefact it belongs to, so an old one is never believed.
- **First form (`d3`):** decode the old one, encode both without positions. `x12-e4` parse / check / build 10.0 → **17.7 s**, `x12-e9` 2.6 → 4.3 s (M). The decoder writes every type out in full (R).
- **Now (`d4`):** both files are decoded with zero positions and with each type as its row number; the rows are compared once. `x12-e4` 10.9 s, wall 46.8 → 39.9 s; `x12-e9` wall 5.0 → 3.6 s (M).
- Known loss: a build that loads everything puts the plain hash of an artefact in the definitions file, so a module with a comment history is computed once more (R).

## 5. Memory

| | Off | On |
|---|---|---|
| `nl-e1`, peak RSS, GB (M, `d4`) | 2.02 | 1.59 |
| `x12-e4`, peak RSS, GB (M, `d4`) | 3.94 | 3.61 |
| `x12-e4`, **highest live set** after a major collection, 23 collections forced (M) | **1,811 MB** | **1,633 MB** |

- By default a major collection starts when 3 times the last live bytes were allocated (R, `MAJOR_GC_LIVE_BUDGET`). So `x12-e4` has 7 to 8 of them, and the peak is what has gathered since the last.
- `we-front`'s 4.12 GB: its last collection fell at 27.1 s and found 1,564 MB live after it; in the "off" run beside it (3.69 GB) it fell at 25.3 s with 813 MB (M, its logs). The 3.02 GB came from another run.
- `xa-rebase`'s two runs of `x12-e4` (`all`, `never`) allocated exactly the same bytes and differ by 0.2 GB (M).
- So: no leak, and the front holds *less*. For peak memory compare live sets (`cfg/heap-often.json`, `live.py`), not RSS.

## 6. Correctness (M)

"Right" = the bundle of a full build, and the log shows skipping and the use of the front file.

| Test | Binary | Result |
|---|---|---|
| 27 edits, no edit, clean build; everything on | d3 | all right, no fall-back |
| `nl-e1`, `nl-e5`, `x13-e1`, `x12-e9`, `x12-e4`, clean, chain of 6 | d4 | all right |
| Bits off: 9 edits, no edit, clean | d3 | all right |
| **Check mode**, workload: no edit, `nl-e1`, `x13-e5`, `x12-e4`, `x12-e9` | d4 | right, no row differs |
| 137 small programs (24 `holes`/`plain`, 57 `test/relations`, 56 of `xa-rebase`): edit; chain edit, back, edit | d1, d3 | 548 of 548 each |
| the same in **check mode** | d2, d3, d4 | 548 of 548 each |
| the same from the edited program back | d2 | 536 of 536 (3 programs cannot be reversed by text) |
| 137 programs, comments before, between and after the edit | d4 | 685 of 685; ends at check 1 when it should, 411 of 411 |
| `Debug.*` with `--debug`, 6 edits x 4 builds, check mode | d4 | 24 of 24 |
| Random programs with point-free definitions and aliases | d1, d4 | 250 and 100 right |
| the same in check mode | d2, d3 | 250 and 200 right |
| `xa-rebase`'s kind, edits of imports | d1 | 100 right |
| Random write-back chains of 6 (two sets of 30; then 30 in check mode; 30 more) | d1, d2, d3 | 360, 180, 180 right |

**The check mode can fail:** on its first run it stopped all 137 programs, because it named lambdas differently in the two halves (a mistake in the check), and later it found the stubs with old positions.
It compares: the entries of the front file, declared types, definitions with their hashes, sites, free locals and numbers. It does not compare bodies loaded later.

## 7. What a production version needs

| | Front per module | Tail | Key without positions |
|---|---|---|---|
| Format | version and hash of the compiler in the front file (now only a tag); one encoder for artefact and stub | the 32 pool units under one key; the key must hold the version of the descriptors | `.ecotp` with a version; better: the hash without positions inside the artefact |
| Fall-backs | whole load when: no file, other packages, not of this state file, an alias of a *kernel* is changed or new, more than 100 modules or 5 rounds. All are silent now: count them in `--stats` | miss: descriptors made as today. A key per bucket would cure `nl-e5` and `x12-e4` | any doubt: the plain hash |
| To do again | entries made while the modules are first loaded (saves most of 1.8 to 2.8 s, E); two builders (`fromFront`, whole) into one | hash of 52 bits per type → both lanes: a collision is silent | `OptimizedNP.elm` is a generated copy of 2,493 lines: positions as a parameter of the one encoder and decoder |
| Invariants | "not loaded" is a state of its own and never reads as absent; the list below; any new pass that reads another module's definition must add its fact | a pool key covers every input of a descriptor: types, runtime types, layouts | nothing that reaches the bundle depends on a position |
| Tests | `holes/`, `runs.py`, check mode as a test target, random point-free programs | an edit that adds a type; one that changes a layout | `comments.py`; one test per node kind that a change other than the position is seen |

**Facts that cross modules, to be listed in an invariant (R):** counters of type variables, lambdas and arrows; alias chains and the kernels they name; per global: kind, declared arity,
arity before and after expansion, cost class, alias cost class, is it a constructor, links, annotation, signature; per lambda: holder, site, free locals with depth; per module:
unions and aliases, **imports**, use of `Debug`, names used by its bodies.

## 8. Dead ends
- Hash while encoding (section 4). Comparing by encoding twice (section 4).
- Dependency sets of the artefacts cannot be used to find the users of a changed global: they are written empty (`we-front`; still so, R).

## 9. Not verified
- 21 of the 27 edits were run alone with `d3` only, not with `d4`.
- Clean-build cost beyond the front file's own step: the two slow runs are put down to the machine without proof.
- Ports and flags at full size; packages that change (only the rule "load whole" was read); another compiler version meeting an old front file.
- Error messages: a stub has no positions, and reused specs already come back without any (`SpecCodec`, R). `DynamicTypes.message` prints line and column, so such an error could show line 0. I did not try it.
- Two builds at once on one cache; a build stopped between writing the state file and the front file (by reading: the hashes do not fit and the build loads whole).
- Hash collisions; JVM output; `mono.validate`; project gates (none were run).
- That no fourth place reads "not loaded" as "absent". The check mode covers what is compared at the start, the bundles the rest.
