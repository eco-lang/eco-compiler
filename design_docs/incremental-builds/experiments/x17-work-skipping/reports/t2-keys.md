# t2-keys: cache keys, hash trees, and splitting the key of an action from the identity of its result

M = measured on the P machine (container, Xeon 6521P, 24 CPUs, 15 GB), one run each. R = read in the code. E = estimated.
"Today's compiler" is `eco1`, built from a copy of `/work/compiler/src` of 2026-12-28 plus switches for the experiments.
Builds are of the frozen compiler source, optimized mode, each starting from the caches of the unedited program.

**Note:** `/work/build/compiler/build-kernel/bin/eco` is from 2026-12-27 18:50 and older than the source (2026-12-28 10:47). Its state file has another format. Numbers taken with it are not numbers of today's compiler (M: my parser failed on its file).

## Answers in short

1. **The suspicion is right about time, not about accuracy** (R, M). The unit key is made of slices. They need the final graph and all tables, so they come about 17 s into a 20 s build. But the key is accurate: 259 unit misses over 27 edits, 253 with a really different fragment, 6 false.
2. **The two tables exist already** (R). `key/*.ecuk` maps unit key to fragment hash, `frag/*.mlirbc` maps hash to content. Splitting them again gains nothing. What is missing is an *early* key in front.
3. **A root hash works and is small** (M). No edit: **19.54 s to 0.53 s**, same bundle. A finer one, 2.3 s into the build, also catches a comment-only edit and an unused function. It catches 3 of 27 edits; it does nothing for an edit that changes code.
4. **An early key right after monomorphization predicts the changed units well, but not safely by itself** (M, simulated). The spec's own record finds all really changed units in 25 of 27 edits. It misses one unit in `nl-e2` and one in `x13-e9`. A missed unit is wrong output. The cause in `nl-e2` is a fact that travels from caller to callee, so hashing "what I call" can never find it.
5. **So the split does not replace the plan's asks and offers. It is the same thing** with the reads named per spec, not per part.

## 1. Inventory

"Early" = known before the work that a hit saves. "Cutoff" = a changed input whose own result is equal stops there.

| Cache or hash | Key made of | Known when | Deep or shallow | Cutoff | A hit saves | Cost of key and check |
|---|---|---|---|---|---|---|
| `d.dat`, header | hash of elm.json, config hash, kernel package, fingerprint of local packages | at start; early | flat | no | solving dependencies, package artefacts | part of dependency check, 0.19 s (M) |
| `d.dat`, entry per module; `.eci` | source hash; per project import the interface hash or, if it differs, the hash of the asked part (CANON_007) | early, imports first | shallow | yes, twice: equal interface, equal asked part | compiling the module | parse / check / build 0.14 s with no edit (M) |
| `.ecot` (typed graph) | none of its own; valid with the `d.dat` entry. Contains source positions | - | - | no: a comment changes it | - | load of all 325: 0.85 s, always (M) |
| Definitions file, per module | hash of the `.ecot`; hash of interface and signature of every foreign global it names | early, imports first | shallow | yes | hashing the module's definitions | signature inference 0.12 s (M) |
| State file, per spec | global + demanded type; then static hash (body, interfaces, signatures) and logged facts (`ReadSet`) | after signature inference; early | shallow, through interface and signature hashes | yes | translating the spec | load 2.3 s + work loop 1.3 s, though nothing is translated (M) |
| State file, per section | every spec of the module taken, same number | after the work loop; late, but only for writing | flat | - | encoding the section | write 5 ms with no edit, 126 ms after `nl-e1` (M) |
| Slice, per spec | final node; symbol and unit; six table rows; entries of the specs it names; closure symbols; stamp | after global optimization and all tables; **late** | shallow: signature and rows of a callee, not its body. Rows are followed further | yes | nothing itself; feeds the unit key | **2.2 s, every build** (M) |
| Unit key | stamp, label, sorted (symbol, slice) | after all slices; **late** | flat over the unit | yes | generating and encoding the unit | in the slices |
| Fragment store | hash of the content | after generation | - | it *is* the result id | storing twice | lookup 0.39 s, replay 0.37 s (M, pm logs) |
| Type descriptor pool unit | the descriptors generated | after generating them; late | flat | yes | encoding only | in trailer, 0.24 s |
| `link` / trailer | not cached | - | - | - | - | trailer 0.24 s, every build (M) |
| Manifest `.ecum` | list of units of the last build; for sweeping only | end | - | - | nothing | - |
| Back end objects (`jit-cache`, `eco run` only) | unit fragment and options | after the front end | shallow | yes | lowering a unit | not measured |
| **Whole program** | **does not exist** | - | - | - | - | - |

What stands out: every cache up to the state file has an early, shallow key with cutoff, as build systems recommend. After the state file nothing is asked until the slices. In between lie 2.3 (representation) + 1.1 (inlining) + 2.7 (global optimization) + 2.2 s (slices), all run over the whole program.

## 2. Effectiveness over the 27 edits (M)

Per edit in `an.out`; made by `an.py` from dumps of all 27 edits. Sums:

| Cache | Recomputed | Result really different | False or avoidable |
|---|---|---|---|
| Modules compiled | 51 | 50 `.ecot`, 24 `.eci` | 1 (`x13-e1`: its artefact is byte-equal, but the source hash must differ) |
| Spec records found but invalid | 1,097 | 374 changed (plus 1,640 gone and 1,673 new keys) | **69 recomputed to the same content** (55 of them in `x13-e4`, 7 in `x13-e5`, 4 in `x13-e7`, 2 in `x12-e3`, 1 in `nl-e5`) |
| State sections | 118 | 118 | 0. In `x13-e7` the two differ only by the stored static hash |
| Slices of specs in both programs | 446 | - | see units |
| Units | 259 | 253 | **6** |

(Invalid records that were neither changed nor equal had their key vanish, mostly in `x12-e4`, where a record type is part of the key.)

The six false unit misses:

| Edit | Units | What in the key changed (M: the column; R: the reason) |
|---|---|---|
| `x12-e5`, `x13-e8` | 1 + 1 | c1, the node. A parameter was renamed, and `nameE` (`Slices.elm:722`) writes local names |
| `x13-e3` | 1 | c1. The call goes through a new wrapper that is inlined, so the numbers in `mono_inline_<n>` shift. `counterName` (`Slices.elm:755` ff.) renumbers `$ka<n>` and `mono_cse_<n>` but **not** `mono_inline_<n>`. That this is the only difference is inferred, not dumped |
| `nl-e5` | 3 | c1, in 2 cases also c3. A constructor was added to `Config.ParallelOpt`, and the type digest contains the layout of a mentioned type, though the code does not use it |

Curing them saves well under 0.1 s per edit (E): one unit is generated in milliseconds. It matters only as a condition for a program-level cutoff.

**Granularity:** the missed units held 29,831 specs, of which 1,792 (6 %) had a changed or new slice (M). Without `x12-e4` it is 6,589 and 401. Smaller units would generate less, but generation is not where the time is.

## 3. Slices

- **Shallow** (R). From a callee only its symbol, signature and table rows go in. A callee's body goes in only through what was inlined, which is then part of the caller's own node, or when a `Bytes.encode` body is read.
- **Why 2.0 to 2.2 s** (M, probe in the compiler, no edit):

| Work | ms |
|---|---|
| Walk over 15.6 M items, encode nothing | 1,422 |
| + encode to 118 MB | 1,503 |
| + hash | 1,535 |
| All (tables, callee entries, sorting, unit keys) | 2,007 |

  So hashing costs about 0.03 s and encoding 0.08 s. A faster hash or a smaller encoding gains nothing. **The walk is the cost.**
- **How many change:** 0 to 11 per small edit, 162 for `x13-e4`, 183 for `x13-e5`, 1,391 for `x12-e4`, of 44,646.
- **Can a slice be reused?** Only if the node is known to be equal *without looking at it*. To compare it means to walk it, which is the cost. So it needs the list of specs that the late passes really touched, and that exists only if the passes themselves skip. Reusing slices alone gains nothing; with the plan's stage 3 it comes free.
- The inputs would be: own node before the late passes, bodies copied into it, rows of the specs it names, layouts of the types it mentions, symbols of its lambda-set members.

## 4. The split, concretely

**Scheme.** (a) After naming, `action(spec) = hash(own mono node, own symbol, result ids of exactly what it read last time)`. (b) `action -> result ids (offer, slice)`, `unit key -> fragment hash`. (c) `hash -> content`.

**Simulation** (M, `sim.py`, from state files and fragments of the 27 edits). A unit is called dirty if it holds a spec that...

| Rule | Units called dirty, not counting `x12-e4` | Really changed but missed | Called dirty for nothing |
|---|---|---|---|
| ...has a changed, new or vanished record | 81 | 2 | 5 |
| ...or refers directly to one | 141 | 1 | 64 |
| ...or reaches one through any chain (deep key, no cutoff) | 375 | 1 | 298 |

Reading it:
- **The own record is nearly the whole answer.** After the cures, an edit seldom changes code outside the specs whose monomorphized form changed.
- **A deep key is safe against callee changes but far too wide**: `x13-e8`, a renamed parameter, marks 65 units; 0 change. A shallow key with cutoff is right.
- **The miss in `nl-e2`** (M: its node and closure symbols changed, its record did not; R: why): a lambda was added before another one in `Prune.rebuild`. The old lambda's symbol shifts. The unedited `Array.indexedMap` calls it through its lambda set, so its code changes, while its record and all it refers to stay equal. Even the deep rule misses it.
- **The miss in `x13-e9`** is the ordinary kind: `Name.hasDot` changed and is inlined into `Parse.Kernel.toPrefix`. The direct readers catch it.
- **In `x12-e4`** 65 specs with equal records had changed slices, through layouts and closure symbols. Their units were dirty anyway, so the unit count hides it.
- So the key needs at least: own node, symbols of the lambda-set members, layouts of mentioned types, and what the passes read of callees.

**Against the plan's rules:**

| Rule | With an action key |
|---|---|
| Whole-program decisions (kernel-seen types, meets, `$hashed`) | Not solved. They must be computed first, and each spec then reads its own answer |
| Vanished specs | Works for the reader, since the id it read is gone. The unit's list of members must be in the unit's action too |
| Lambda numbering | Works if the member symbols are read. They are known after naming, so early |
| Call cycles | Not solved. In a cycle no result id is known first. The cycle must be one action |
| A changed callee | Its new result id exists only after its passes ran. So work goes callee first, or in rounds as in the plan |

**Difference from asks and offers.** An ask is "names and one hash of their values", an offer is the result id. It is the same verifying trace, per unit in the plan and per spec here. Per spec it is more exact, but 55,600 traces must be read and compared, and that is what sank S15c. **Keep the plan's per-part form.**

**Is `ReadSet` that already for monomorphization?** Yes (R). It is a verifying trace: static facts from the definition, and logged facts for what a translation asked. It is accurate: 69 of 1,097 invalid records came out equal, and I saw no wrong hit, though I did not compare with builds that have the state file off. `check-read-set.py` tests both directions on a small program; I read it and did not run it. The late passes have no such log. Each would need recording accessors.

## 5. Hash trees and a root

There is no root (R). A no-edit build takes 19.5 s because the front end asks "did anything change?" per module, then per spec, then per unit, and never for the program: it loads and assigns ids (1.6 s), monomorphizes from the file (7.6 s), runs all late passes (6.1 s) and makes all slices (2.2 s), then finds 582 hits.

I built three roots:

| Root | Made of | Known after | Matches | Build time (M) |
|---|---|---|---|---|
| **K1** | stamp, elm.json, local packages, hashes of all `.ecot` | 0.35 s; costs 0.06 s | no edit, `x13-e1` | **0.53 s** (from 19.54) |
| **K2** | position-free hashes of all definitions, all type declarations, kernel aliases | signature inference, 2.2 s | also `x12-e9` | 2.71 s; `x12-e9` 6.39 s |
| **K3** | as K2, but only facts that a live record reads | same | also `x12-e6` | 2.63 s; `x12-e6` 2.64 s |
| K1 without positions | as K1, but each typed graph hashed with its positions set to zero (`np.py`) | after compiling the changed modules | expected: also `x12-e9` | **not measured**: built (`eco2`), never run, because the build lock did not come free. About 4 to 4.5 s for `x12-e9` (E: its 6.39 s less graph load, ids and definition hashes) |

- All 27 edits were checked for the keys: each root matched on exactly these edits and no other, and every match had the bundle of the unedited program (M). The skips themselves were run on the edits in the table, all with equal md5.
- `x12-e9` needs 6.4 s because its large module is compiled again. In the sweep its full build took 28.2 s, but that run was disturbed; do not use it as the baseline.
- **Four more edits give the same bundle but match no root:** `x13-e7`, `x12-e5`, `x13-e8`, `x13-e3`. For `x13-e7` all records come out equal, so a comparison after the work loop would catch it, about 6 s in (E). The others need local names left out of the hashes.
- **A tree below the root is not needed.** With 325 modules one flat list is hashed in 0.06 s. A tree by package would help only if reading the parts were the cost.
- **Not covered by my roots:** checks that report errors outside live code. K3 skips them, so an unused function with `Debug.log`, or another check over dead code, could pass where a clean build fails. K1 and K2 do not have this problem, because everything they skip on is unchanged. K3's stored trace is also wrong in chains of edits in my prototype (`patch2.py`, not applied).

## 6. Proposed changes to the plan

1. **Add K1 as a stage of its own, first.** Small, independent, 19 s for every build without a change. The bundle must be stored by hash (24 MB), or put together again from the manifest's fragments, about 0.4 s (E).
2. **Make K1 free of source positions**. Hash each typed graph with its positions left out when the module is compiled, and keep the hash beside it. Then comments and formatting are caught too, before the typed graphs are loaded. It takes the place of K2.
3. **Leave K3 out** until the checks on dead code are settled. It catches one more edit of 27.
4. **Do not split the unit cache.** It is split, and 98 % of its misses are real.
5. **Keep per-part asks and offers.** Start the first round from "records changed", not from the ring: the own record found 25 of 27 edits' units. The ring only has to be *checked*, by comparing asks.
6. **Make the symbols of lambda-set members an ask.** `nl-e2` is a ready test for it.
7. **Do not work on slices alone.**
8. Small: let `counterName` cover `mono_inline_<n>`; needs a check that such names never show in the output.

## 7. Not verified

- **K1 without positions was compiled but never run.** Proposal 2 rests on K2, which did match `x12-e9`, and on an estimate.
- The direct-reader rule used the references in the state file, not the inliner's recorded copies. That run was queued and cancelled.
- The early key was simulated from dumps, not built into the compiler. It says which units would be redone, not what the bookkeeping costs.
- The 27 edits do not show every way a change can travel (`design_docs/incremental-builds/13-forward-delta-global-phase.md`, 4.3). "25 of 27" is not a safety argument.
- In the simulation some new records have no symbol of their own (merged into another spec, or a name I could not map: 224 in `x12-e4`, 0 to 2 elsewhere). They are counted by their global's other new specs only.
- No test suite or gate was run. No chain of edits. Development mode was not measured.
- Timings are single runs, on a machine where other tracks were working.

## Files

All in `/tmp/claude-1000/s/122492253417/scratchpad/inv/t2-keys/`: `src-eco1` and `src-eco2` (the changed compiler sources), `patch1.py` (roots and probe), `np.py` (K1 without positions), `an.py`, `an.out`, `why.py`, `tot.py`, `sim.py`, `sim-refs.out`, `statefile.py`, logs in `w/log/` and `*.log`.
