# t1-load: what a warm build reads and never needs

Machine: P machine (Xeon 6521P container, 24 CPUs, 15 GB), shared with other tracks. Every time is **one run**; differences under about 0.3 s are noise.
**M** measured, **R** read in the code, **E** estimated. Paths are under `/work/compiler/src`.

## 0. The answer

1. **A build with no edit can end after 0.64 s instead of 19.9 s (M).** Hash all inputs, compare with the last build, copy the kept output.
2. **An edit that leaves the program as it was (a comment, an unused function) can end after 7.3 s instead of about 19.5 s (M).** After the work loop the state file is unchanged; then the last output is right.
3. **For a real one-function edit, loading the state file and the work loop take 3.6 s, and nearly nothing of what they read is needed.** Installing the records in bulk takes 0.6 s off the loop (M, against `nl-e1` and no edit without it; not in `x13-e5`). A second file with a shared table takes another 0.6 s off, but costs more to write than it saves as built. Not reading the sections at all needs the later passes to stop asking for nodes, so it only pays together with stages 3 and 4 of the plan.
4. **The floor for `nl-e1` is about 3 s (E),** if every pass keeps to the changed parts.

**Warning about the baseline (M).** `/work/build/compiler/build-kernel/bin/eco`, which COMMON.md calls today's compiler, is older than 55 files of `/work/compiler/src`. It writes state file format 2; the source says 4. Its full build has md5 `00031acdc315`, today's source gives `25bdda214fc1`. I built `today` from the unchanged source and compared with that. Tracks that time or compare md5s with the old binary mix two compilers.

## 1. What was done

- Built the unchanged source (`today`) and ran `base` and `nl-e1` with it. The `none` and `x13-e5` runs of `today` were cancelled to free the lock.
- Built one prototype (`v2`, sources in `src3/`) with switches in `test.load`. With all switches off it is the unchanged compiler plus finer timer lines; those runs are the reference below.
- Took the state file apart with `tools/state.py`.
- Reference md5s for all 27 edits: the full builds in `../../pm/log/all2.txt`. My own runs agree on `base`, `nl-e1` and `x13-e5`.

## 2. Step by step, `nl-e1`

Times from run `a-nl-off` and the probes of `a-nl-probe` (M). "Needed" is what the edit itself needs.

| Step | Reads | Time | Needed for `nl-e1` | Why the rest is read |
|---|---|---|---|---|
| Dependency check | d.dat 1.2 MB, i.dat 0.5 MB, file times | 0.15 to 0.25 s | nearly all is a check | not looked into further |
| Typed graph load | 324 `.ecot`, 11.2 MB, and packages, 2.9 MB | 0.85 s: files read and hashed 0.07, decoded 0.41, packages 0.14, rest merging | `.ecot` of the module and its 8 direct imports, 0.33 MB, 3 % | next section |
| Id assignment | nothing | 0.41 s | the same 3 % | numbers all type variables of the merged graph; also walks all bodies for `Debug` (`Builder/Generate.elm:963`) |
| Pre-mono passes | nothing | 0.42 s: aliases 0.07, eta 0.18, debug 0.07, kernel values 0.08 | the same 3 % | each rewrites the whole graph; they could run per module before the `.ecot` is written (E: the alias pass looks across modules and needs a check) |
| Setup, signature inference | definitions file 1.4 MB | 0.21 + 0.12 s | 1 module of 473 inferred | setup builds tables over all nodes: free locals, lambda holders, kernel aliases, global ids |
| State file: load | 21.4 MB | 2.3 s | 3 of 411 sections change; about 6 of 55,600 specs are translated | section 3 |
| Work loop | nothing, decodes the nodes | 1.3 s | about 6 specs | section 3 |
| State file: write | writes 21.4 MB | 0.15 s | 3 sections | the rest is copied as bytes |
| Unit cache lookup | 582 records 7.0 MB, fragments 24.0 MB | 0.41 s | 2 units change; all fragments go into the output | output is one file |
| Cache replay | nothing | 0.37 s | the types of 2 units | registers the types of every record again |
| Trailer | nothing | 0.24 to 0.26 s | none unless a type is new | makes all 12,043 type descriptors, then finds them in the cache |

`today` itself gave 22.3 s for `nl-e1` with a typed load of 1.3 s and a cache lookup of 1.5 s, the prototype with switches off 21.5 s with 0.85 and 0.41 s. The two build the same code there, so this is the disk cache and noise.

## 3. State file and work loop

**What the 21.4 MB hold (M):**

| Content | Count | MB |
|---|---|---|
| Nodes, encoded | 55,596 | 7.1 |
| Type and member rows | 569,982 (412,722 distinct) | 6.0 |
| Strings | 146,360 (45,251 distinct) | 3.3 |
| Lists in records: strings and specs | | 1.5 |
| Heads of specs | 55,596 | 1.1 |
| Lists in records: rows | 529,812 | 1.1 |
| Keys of specs in other sections | 40,308 | 0.65 |
| Static hashes and reads | 25,084 reads | 0.6 |

68 % of the rows are function types. `elm/core/List` alone has 3.6 MB and 12,794 specs; the median section has 14 KB and 26 specs.

**Where 3.6 s go, and what the prototype makes of it (M):**

| Part | Off, `nl-e1` | Off, no edit | Bulk and shared table, no edit | What it does |
|---|---|---|---|---|
| Cut and decode | 0.54 | 0.51 | 0.51 | Elm values for all heads, rows and lists |
| Rows | 0.72 | 0.70 | 0.54 | every type into the shared type table |
| File specs | 0.77 | 0.76 | 0.57 | `Engine.enqueueSpec` for each spec |
| Outside keys | 0.08 | 0.08 | 0.07 | |
| Checks | 0.22 | 0.21 | 0.02 | `checkRecord` for each spec |
| Work loop | 1.3 | 1.3 | 0.67 | |
| **Sum** | **3.6** | **3.6** | **2.4** | |

**Why the work loop takes 1.3 s though nearly all is copied.** It does not translate, it *installs*: for every reachable spec it takes the record, brings in its rows, decodes its node, enters it in the registry, looks at its references, and runs two watchdogs (`SpecState.install`, `Engine.checkScheduledSpec`). Decoding all nodes takes 0.54 s (probe). The other half is bookkeeping per spec, and installing in bulk removes most of it: 0.62 to 0.73 s remain in the 19 edits that translate little (their loops were not timed without it, except `nl-e1`). `x12-e4` and `x13-e4` translate much, 9.5 and 3.8 s, and were not compared.
The watchdog against endless recursion walks up to 100,000 ancestors (`Engine.elm:2356-2427`). For a stored record it can find nothing new.

**What is needed of all sections, and by whom (R):**
- *Reachability:* the list of specs that each record names. It is stored (`body.specs`), but `reachableSpecs` walks the nodes instead.
- *Settles, merge, naming:* the contributions, made from the nodes in 1.0 s. The existing check `test.loopCheck` bit 64 shows that settles to naming do not read nodes, only contributions.
- *Merge, prune and late passes:* rewrite or read all nodes. **This alone forces the decode today.**
- *Rows and filing:* later passes ask the registry for the type of any spec, so all are brought in. 363,030 of the 570,000 rows are reached from filing types alone, so loading "only types of specs" saves little.

**So laziness inside today's design gains little.** The load gets short only when a section can stay bytes to the end: contributions stored per section, late passes on the changed parts, copied sections named by an index.

## 4. Prototypes

### 4a. End early when nothing changed

- **Check 1, before the typed graph load:** hash of all `.ecot` files, all package artifacts and the compiler's stamp. If equal to the last good build: write the kept output.
- **Check 2, after the work loop:** if no section of the state file changed (`SpecState.unchanged`) and the hash of all union declarations is equal, the graph is that of the last build: write the kept output.

| Run | Before | With the checks | md5 as full build |
|---|---|---|---|
| no edit, check 1 | 19.9 s | **0.64 s** | yes |
| no edit, check 2 only | 19.9 s | 7.45 s | yes |
| `x13-e1`, comment | 19.95 s | 7.28 s | yes |
| `x12-e6`, unused function | 19.46 s | 7.40 s | yes |
| `x12-e9`, comment | 23.29 s | 11.56 s | yes |
| `x13-e7`, annotation | 19.77 s | 20.1 s, not taken | yes |
| `x12-e5`, `x13-e8`, parameter renamed | 20.1, 19.8 s | 20.3, 20.2 s, not taken | yes |

"Before" for `none` is run `a-none-32`; for the edits it is the full build in `all2.txt`, made by another build of the compiler with skipping off (same machine).
- **Cost** when neither applies: about 0.19 s of hashing. It is a second reading of the files; joined with the typed load it would be about 0.05 s or less (E). Storage: one more output, 24 MB.
- The last three rows have the same output as `base` too, but 1 to 4 records change, by annotation or parameter names. Stage 3 handles them, this check cannot.

**Not proven.** Check 2 rests on: the graph after the loop depends only on records, union declarations, stamp and entry module. I read no other input, but ports, flags and `lambdaHolders` need a test each before this is relied on. The union hash of the prototype is a weak sum and must become a real hash.

### 4b. Load in bulk

Switches: a shared table of rows and strings (2), bulk install (4), checks per section (8), bulk filing (16).

| Run | Load + loop | Total | md5 |
|---|---|---|---|
| `nl-e1`, off | 3.6 s | 21.5 s | reference |
| `nl-e1`, bulk install only | 2.9 s | 19.1 s | equal |
| `nl-e1`, all four | 2.3 s | 21.5 s, of which 2.9 s make the shared table anew | equal |
| no edit, off | 3.6 s | 19.9 s | reference |
| no edit, all four | 2.4 s | 18.4 s | equal |
| `x13-e5`, off | 3.6 s | 22.9 s | reference |
| `x13-e5`, all four | 3.2 s | 24.7 s, of which 3.1 s make the shared table anew | equal |
| `nl-e1`, 4+8+16 without the shared table | 3.2 s | 20.0 s | equal |
| `x13-e5`, bulk install only | 4.0 s | 25.1 s | equal |
| `x13-e5`, 4+8+16 without the shared table | 3.9 s | 22.9 s | equal |

- **Only the bulk install works by itself.** Switches 8 and 16 do nothing without the shared table: runs with 4+8+16 still show 0.23 s of checks and 0.83 s of filing. The cheap checks need the distinct reads of each section and the old union and arity hashes; the bulk filing needs rows numbered for the whole program.
- **What each brings (M, from the steps):** bulk install 0.6 s, checks 0.2 s, rows 0.2 s, filing 0.2 s.
- **The shared table does not pay as built.** Only 28 % of the rows are duplicates. It adds a second file of 19.3 MB and the prototype rewrites it whole for 3 s after each change. Updating it in place was not tried. The cheap checks need no such table, only a short list in each section's head (E, not built).
- **`x13-e5` gains nothing from the bulk install:** loop 1.4 s without, 1.2 to 1.4 s with (4 runs). I expected that a changed function hides those below it from the bulk step. An analysis of the state file refutes that: without all of `Reporting.Doc`, 55,544 of 55,596 specs stay reachable. **Not explained.** 191 specs are translated anew there.
- **The gain is hardly visible in whole builds.** Over the 23 edits that ran to the end with switches 4+8+16+128, the median is 0.2 s faster than the full builds in `all2.txt`. The hashing of check 1 costs 0.19 s of it, and the two binaries differ. Trust the step times, not the totals.

### 4c. Correctness

All 27 edits were run with check 2, 24 of them also with the bulk install. **All 27 bundles have the md5 of the full build.** 3 edits ended early (`x12-e6`, `x12-e9`, `x13-e1`), the other 24 ran to the end. The shared table was tried only on `nl-e1`, `none` and `x13-e5`; check 1 only on `none`.

## 5. The floor for `nl-e1`

All E, from the measured parts:

| Step | Seconds |
|---|---|
| Start, dependency check, compile the module (M today: 0.3 to 0.4) | 0.4 |
| Hash all inputs (M: 0.07 to 0.18) | 0.1 |
| Typed graph of the module and its imports, ids, pre-mono | 0.1 |
| Signature inference (M today 0.12, whole definitions file) | 0.1 |
| Index of all sections: names, hashes, references, contributions' keys; about 3 to 5 MB | 0.2 to 0.4 |
| Translate 6 specs, liveness on integers (P: 0.08) | 0.1 |
| Registry decisions on touched keys | 0.2 |
| Late passes on changed parts and ring (P: 1 s for 2,000 specs) | 1.0 |
| Read all fragments, write the output (M today: lookup 0.41, write 0.03) | 0.3 |
| Write changed parts and index | 0.1 |
| **Sum** | **about 3** |

A pass that still goes over everything adds its present cost to this.

**The smallest set of data in memory:** the index; full sections of the changed modules and their ring; `.ecot` of the changed modules, their direct imports, and the homes of specs to be translated again; per module the names of lambda holders and kernel aliases; union declarations (or a hash and those asked for); the fragments as bytes.

**A store that hands over exactly that:** one index file, read whole. One body per module (rows, strings, nodes, contributions), read on demand, copied as bytes otherwise. References between modules by stable name, numbered per build only when a body is opened. The typed side already has one file per module; it lacks only the facts above in an index.

## 6. Plain waste

| What | Where | Cost |
|---|---|---|
| All interfaces and fingerprints of packages are decoded and dropped | `Builder/Deps/Details.elm:482` | part of 0.14 s (M for the whole) |
| `Warm.filed`, a Dict of all specs, is used only by the verify mode | `SpecState.elm:797, 1779` | part of filing |
| Recursion watchdog for stored records | `Engine.elm:2356` | part of the loop's 0.6 s |
| References found by walking nodes though stored in the record | `reachableSpecs` | 0.07 s (M) |
| All bodies walked for `Debug` in each build; one bit per module would do | `Builder/Generate.elm:963` | not timed |
| 12,043 type descriptors made, then found in the cache | trailer | 0.25 s (M), if a hash of the type list is kept |
| `mergeBodiesDiffer` compares merged bodies for a statistic only | `mergeConvergedSpecs` | not timed; registry track |

## 7. Changes proposed for the plan

1. **New stage before stage 0: end early (4a).** Small, independent of all other stages, and the largest gain found here. Tests: ports, flags, a changed union, a changed setting, another entry module, a failed build in between, a damaged or missing kept output.
2. **Stage 0 also gets the bulk install,** which skips the watchdogs for stored records: 0.6 s (M). With it, checks per section, for which each section must list its distinct reads: 0.2 s (E without the shared table). Drop `filed` outside the verify mode.
3. **Do not build a shared row table** beside the state file.
4. **Stage 5 is not optional if 5 to 6 s is the aim, and its format belongs to stage 1.** State load and loop are the largest block left after stages 3 and 4. A store by part whose facts sit in a second file beside a state file that is read whole would have to be made twice. Put state section and facts of a module in one body, and the references and contribution hashes in the one index.
5. **Add a stage for what lies before monomorphization:** typed graph per module on demand, ids and pre-mono passes per module. 1.7 s today, about 0.2 s (E). The plan lists it as "not touched".
6. **Trailer and replay:** keep the list of types per unit in the index. About 0.6 s today.

## 8. Not verified

- Why `x13-e5` gains nothing from the bulk install.
- No test suites were run. No chains of edits. No development mode, no program other than the compiler.
- The end-early checks were not tried with ports, flags or a changed setting.
- Per-module pre-mono passes and the store of section 5 were not built.
- The clean-build cost of keeping the output (one 24 MB write) was not timed apart.
- Raw results are in `b1.out`, `b2.out`, `b3.out`, logs in `p/log` and `q/log`.
