# What today's Eco compiler repeats after a small edit

Track `trace`, 2026-12-27. All code references are relative to `/work/compiler/src` and were read in that tree, which `diff -rq` showed equal to `/tmp/ic/tree/compiler/src`. The compiler run is `/tmp/ic/bin/eco-cur`, built from that tree. Claims are tagged **MEASURED**, **READ** (with file:line) or **ARGUED**.

Words used below. A *spec* is one global at one concrete type, with its lambda sets. A *record* is a spec's stored translation in the solver's state file. A *unit* is one piece of output: the specs of one module (split if large), a pool, or the link unit. A *slice* is the hash of everything the code of one spec is generated from.

## 1. Short answers

1. **After a small edit in A**, A is parsed and checked again, A's facts are computed again, only the changed specs are translated again by the solver, and A's whole output unit is generated again. Everything between the solver's work loop and code generation is done again for the whole program. (Sections 2 and 4.)
2. **B is not rebuilt from source.** It is read from `B.ecot`, its type-checked and optimized typed graph from before specialization. It is read, hashed, decoded and merged in every build, changed or not. B's *specs* come from the state file. B's *output code* comes from the fragment cache. (Section 3.)
3. **The caches save computing, not visiting.** No stage after type checking avoids visiting the whole program. Four stages have persistent caches and do less *work* for unchanged code: signature inference, the work loop, the state-file write and code generation. All four still load or hash an entry for every module or spec. About ten other stages have no cache at all. (Section 2.)
4. **An edit in B reaches A by three separate routes**: the part of B's interface that A asked for, the interface and lambda-set signature of the B functions A names, and the slices of A's specs after inlining. An edit that only follows the third route does not re-check A or translate any spec of A. (Section 4.)

For the compiler itself, "nothing changed" costs 18.2 s and a one-function edit 18.7 s (MEASURED by the run of the launching agent, logs `/tmp/ic/base/nochange.log` and `nl-e1.log`, busy CPUs 0.03 and 0.12). In the second build 6 of 58,387 specs were translated again and 2 of 589 looked-up units were missed.

## 2. Phases: what each processes, what it skips, and how it knows

Times are for the compiler's own source with nothing changed / after edit `nl-e1` (MEASURED, the two logs above).

| Phase | What it processes in every build | What it skips | How it knows | Time |
|---|---|---|---|---|
| Dependency check | Hash of `elm.json`; decodes `d.dat`; fingerprints local packages; checks that each package's typed artifact exists. `Builder/Deps/Details.elm:615, 667-702, 708, 725` | Solving dependencies and building packages | Equal `elm.json` hash, config hash, kernel package, local fingerprints, and artifacts present. If any fails, *all* module entries are dropped (672-698). Same if the marker `d.building` was left behind (657-661). | 0.06 / 0.05 s |
| Crawl, parse, check | Reads and hashes every source file. `Builder/Build.elm:956` | Parsing and checking a module | Source hash equal (975), and for each import: whole interface hash equal (1743), or else hash of the *asked part* equal (1760), and the `.ecot` exists (1281, 1328) | 0.14 / 0.17 s |
| Typed graph load | Reads, hashes, decodes and merges every `.ecot` and every package's `typed-artifacts.dat`. `Builder/Generate.elm:832-861`; `Details.elm:449, 482` | Nothing | - | 0.65 / 0.69 s |
| Id assignment | The whole typed graph. `Generate.elm:996`, `Compiler/PreMono/EntryPrep.elm:102-109` | Nothing | - | 0.36 / 0.39 s |
| Pre-mono passes | The whole typed graph. `Generate.elm:1036`, `Compiler/Pipeline/Steps.elm:214` | Nothing | - | 0.35 / 0.35 s |
| Mono: signatures | Visits every module's stored facts. `Compiler/Monomorphize/Solver/DefFacts.elm:212, 361` | Hashing and inferring a module's definitions | `.ecot` hash equal (401) and joint hash of the facts of the foreign globals it names equal (438) | 0.13 / 0.13 s |
| Mono: state file load | Parses every section, files every spec, checks every record. `Solver/SpecState.elm:641-697, 855` | Nothing | - | 2.5 / 2.5 s |
| Mono: work loop | Visits every reachable spec. `Solver/Monomorphize.elm:4941, 5047` | *Translating* a spec; its record is decoded and installed instead (`SpecState.elm:945`) | Static hash equal (886), logged hash equal (892), names known (895) | 1.3 / 1.3 s |
| Mono: contributions | Every live node. `Monomorphize.elm:614-621`, `Compiler/Monomorphize/Contribution.elm:65` | Nothing | - | 1.0 / 1.0 s |
| Mono: state file write | Hashes and counts by section | The write, if every live spec was taken (`SpecState.elm:1031`); otherwise unchanged sections are copied as bytes (1289-1297) | Taken specs and counts per home module | 0.00 / 0.13 s |
| Mono: settles, merge, assemble, prune, naming | All specs, all members. `Monomorphize.elm:1159-1282, 1410, 1589`; `Monomorphize/Prune.elm:267`; `Solver/MemberNames.elm:166` | Nothing | - | about 2.7 s (sum of rows, no-change log) |
| Representation | Facts of every node, one set of choices, rewrite of every node. `Steps.elm:507, 533, 559` | Nothing | - | 2.1 / 2.1 s |
| Inline, known-ctor, prune | Summary of every spec, then every body is rewritten. `Compiler/MonoOpt/InlineSimplify.elm:970, 1007-1016`; `Steps.elm:800, 856, 874` | Nothing | - | 0.80 / 0.82 s |
| Global optimization | Every node, in several passes. `Compiler/MonoOpt/GlobalOptimize.elm:209-253`, `Steps.elm:989, 1009, 1056, 1086`; order at `Generate.elm:2247-2253` | Nothing | - | 2.6 / 2.6 s |
| Post-opt census | The whole graph. `Generate.elm:2836` | Nothing | - | 0.12 / 0.12 s |
| Codegen: tables | Facts of all nodes and several whole-program tables. `Compiler/GenerateMlir/Backend.elm:306` | Nothing | - | about 0.45 s |
| Codegen: slices | Hashes every spec. `GenerateMlir/Slices.elm:273, 355` | Nothing | - | 1.9 / 1.9 s |
| Codegen: units | Looks up every unit | Generating and encoding a unit's MLIR | Key found with an intact record and fragment (`Backend.elm:1337-1376`) | lookup + replay 0.57 / 0.56 s |
| Codegen: descriptors, link unit | Descriptors are generated again, then their pool units are looked up by content (`Backend.elm:2164`, `Slices.elm:183`). The link unit has no key and is always generated. | Encoding a pool unit | Key of its descriptors | 0.23 / 0.23 s |
| Bundle | Every fragment is copied into the output. `Backend.elm:748`, `GenerateMlir/Bundle.elm:96` | Nothing | - | 0.02 s |

The phases with "Nothing" in the skip column are therefore the answer to "which passes still visit every spec". They are also why the two builds differ by only 0.5 s.

A note on the work loop: it does not search for what changed. It walks the whole reachable graph from the roots, and at each spec it either installs the record or translates. This is what makes a new or a vanished spec come out right without extra bookkeeping (ARGUED from `Monomorphize.elm:5047-5066` and `SpecState.elm:1000`).

## 3. Artifacts

All live under `eco-stuff/<version>/` (paths: `Builder/Stuff.elm:116-196`). The last four rows, and the two solver files, are in `mlir-cache/<stamp>/`. The *stamp* is a hash of the cache format version, the compiler executable and the configuration (`Slices.elm:134-146`), so another compiler or other options never see them.

| Artifact | Written by, when | Contents | Reuse decided by | Lets the build skip |
|---|---|---|---|---|
| `B.eci` | Module check, only if the interface differs from the one on disk (`Build.elm:2367-2379`) | B's interface: exported types, unions, aliases | Its hash is compared by importers | Checking importers of B |
| `B.ecot` | Module check, whenever B was compiled, even with equal bytes (`Build.elm:2430`) | B's typed, optimized graph before specialization, and its type declarations | Source hash and imports in `d.dat`; the file only has to exist | Parsing and checking B; never loading it |
| `d.dat` | After the check, if a module was compiled or an entry refreshed (`Build.elm:2592`) | Solved packages, and per module: source hash, imports, interface hash, and for each import the interface hash, the names asked for, and the hash of that part (`Details.elm:275-358`) | The rules in the first table row | Dependency solving; the basis of module reuse |
| `i.dat`, `o.dat` | Dependency generation (`Details.elm:1173`) | Package interfaces; package objects | Valid with `d.dat` | Re-checking packages |
| Package `typed-artifacts.dat` (in `ECO_HOME`) | Package build | A package's typed graph | Existence (`Details.elm:708`) | Building the package |
| Definitions file (`DefFacts`) | After the loop, if some module was computed again (`DefFacts.elm:288, 746`) | Per module: `.ecot` hash, foreign globals named, joint hash of their facts; per definition: interface hash, signature hash, static hash, and the signature itself | Per module, see table above | Hashing definitions and inferring signatures |
| State file (`SpecState`) | After the loop, if not every live spec was taken | One section per home module; per spec: names, type, filing key, static hash, logged reads and their hash, referenced specs, translated node | Per spec, see table above | Translating a spec |
| Unit record, `key/xx/<key>.ecuk` | Codegen of a missed unit (`Backend.elm:1123`) | Fragment hash, symbols, declarations, lambdas, types, effect managers, counts (`GenerateMlir/UnitRecord.elm`) | File name is the key: hash of stamp, unit label, and the sorted (symbol, slice) pairs (`Slices.elm:301-307`) | Generating the unit |
| Fragment, `frag/xx/<hash>.mlirbc` | Same | The unit's MLIR bytecode | Content hash, checked on read (`GenerateMlir/Store.elm:393`) | Encoding the unit |
| Manifest, `man/<entry>.ecum` | End of build, if it changed (`GenerateMlir/StoreSweep.elm:329-357`) | Entries and fragments used by the last 3 differing builds (134) | - | Nothing; it decides what may be deleted |

**What "summary information" exists.** Two kinds are persistent and are used to avoid work. The first is the per-definition triple in the definitions file: *interface* (kind of node, arity, kernel alias; `Solver/ReadSet.elm:230`), *signature* (lambda sets; 303) and *static* (own body plus interface and signature of everything it names; 629-635). The second is the per-spec slice, which is stored only inside unit keys. Other summaries exist in memory only and are recomputed for all specs in every build: contributions, representation facts, inliner summaries, and codegen facts.

**The important property.** A spec's record depends on the *interface and signature* of what it calls, never on a callee's *body* (READ `ReadSet.elm:616-635`). Inlining happens after the solver, and its effect is seen only by the slices.

## 4. The two-module experiment

### Setup

`/tmp/ic/trace/base/src/{A,B}.elm`. A calls `B.bump` (small, inlined into `A.init`), `B.foldTwice` (generic, used at Int and at String), `B.count`, `B.pick`, `B.summarize` (which calls B's private `secret`) and matches on `B.Shape` with a wildcard branch. The program has 25 live specs, 21 after inlining and pruning, in 6 module or hoist units plus 15 pool units.

Command: `python3 /tmp/ic/trace/tools/run.py /tmp/ic/bin/eco-cur`; output in `/tmp/ic/trace/runs-out.txt`, logs in `/tmp/ic/trace/runs/`. Each edit starts from a copy of the base project with its caches, and is also built with no `eco-stuff`. `names.slicesDump` was on in the incremental builds and off in the clean ones. `tools/state.py` decodes the state and definitions files, to name the specs whose stored hash changed.

### Results (all MEASURED)

"Translated" counts specs the solver translated again. "Units missed" is out of 21 looked up. "Generated" counts specs whose code was generated again because their unit was missed. `ASKED fallback` was 0 in every build.

| Edit | Modules compiled | Facts computed for | Translated | Units missed | Generated |
|---|---|---|---|---|---|
| Nothing | 0 | 0 | 0 of 25 | 0 | 0 of 21 |
| Comment in A, no line moved | A | 0 | 0 | 0 | 0 |
| Comment in A or in B that moves lines | that one | that one | 0 | 0 | 0 |
| Private body in A (`label`) | A | A | 1: `A.label` | 1: A | 8 |
| **(a)** Private body in B (`secret`) | B | B | 1: `B.secret` | 1: B | 9 |
| **(b)** Body in B that A inlines (`bump`) | B | B | 1: `B.bump` | 1: **A** | 8 |
| **(c)** Generic body in B (`foldTwice`), first variant | B | B | 2: `foldTwice` at Int and String | 1: B | 9 |
| (c') Same function, made small enough to be inlined | B | B | the same 2 | 2: A and B | 15 of 19 |
| **(d)** New instance in A (`foldTwice` at Float) | A | A | 2: `A.init`, new `foldTwice` at Float | 3: A, B, one descriptor pool | 18 of 22 |
| **(e)** New constructor in `B.Shape` | A and B | A and B | 2: `B.area`, `A.describe` | 3: A, B, one descriptor pool | 17 |
| (f) New export in B that A does not use | B | B | 0 | 0 | 0 |
| (g) `B.pick` returns its other argument too (new lambda-set signature, same type) | B | B **and A** | 2: `B.pick` at a new key, `A.init` | 2: A and B | 17 |

**Every incremental output was byte-identical to its clean build** (12 edits and the unchanged program), and so were the state file and the definitions file.

Files rewritten: the compiled module's `.ecot` and `d.dat` always; `B.eci` only in (e) and (f); the state file only when a spec was translated; the definitions file when a module's `.ecot` bytes changed; one record and one fragment per missed unit. `A.ecot` was rewritten in no B edit except (e).

### Walk-through: A imports B, and B's inlined function changes (b)

1. Both sources are read and hashed. B's hash differs, so B is parsed and checked. Its interface is the same, so `B.eci` is not written and A is *not* checked. `B.ecot` is written.
2. Both typed graphs are loaded, B's from the bytes just made, A's from `A.ecot`. All packages are loaded too. Ids and pre-mono passes run on everything.
3. The definitions file has a different `.ecot` hash for B, so B's definitions are hashed again. Only `bump`'s static hash differs. A's entry holds.
4. The state file is loaded and all 25 records are checked. `B.bump` fails its static hash. The record of `A.init`, which calls `bump`, **holds**.
5. The loop installs 24 records and translates `bump`. B's section is written again and 6 sections are copied.
6. All whole-program stages run on all specs. The inliner copies the new body of `bump` into `A.init`.
7. All 21 slices are computed. Only `A.init` differs, in its own-node component (`c1`). `bump` itself has no code of its own left, so B's unit is unchanged.
8. A's unit is missed, and all 8 of its specs are generated. The other 20 units come from the cache.

So B's change reached A only in step 7, by comparing a hash of the finished result.

### What the other edits show

- **(a)** The change stops at B. `B.summarize`, which calls `secret`, keeps both its record and its slice.
- **(c) and (c')** One source edit to a generic function costs one translation per instance. Whether A's code changes depends on an inlining decision that A's source does not show.
- **(d)** The new instance belongs to B's section and B's unit, though B did not change. B is not checked and its facts are not computed again.
- **(e)** A is checked again because A asked for the union `Shape`. `B.Circle` and `B.Square` keep their records, but their slices change, because a slice contains the layout of the types it mentions. `A.init` likewise keeps its record and changes slice.
- **(e), a false miss.** A's unit was generated again and gave a fragment with the *same bytes* as before. The slice over-approximates what the code depends on.
- **(f)** The asked-part check works: B's interface changed and A was left alone.
- **(g)** A's facts can change without A's source or `.ecot` changing. Among these edits it is the only case in which a B edit made the solver translate a spec of A while A itself was not recompiled.

## 5. The compiler itself

MEASURED with `/tmp/ic/trace/tools/selfrun.sh <edit>` under the lock, each from a copy of `/tmp/ic/base/project`; counts by `tools/selfcmp.py`. Edits are those of `/work/test/incremental/edits`. The program has 328 modules, 58,383 live specs, 46,429 specs after inlining and pruning, and 589 looked-up units. **The times of these runs do not count**: other tracks kept 1 to 4 CPUs busy (readings 1.03 to 4.19 in `self-out.txt`).

| Edit | Modules compiled | Specs translated | Slices changed or new | Units missed (of 589) | Specs generated |
|---|---|---|---|---|---|
| `nl-e1`: new function with a lambda in `Prune` | 1 | 6 | 4 | 2 | 169 |
| `nl-e3`: body edit in `pruneUnreachableSpecs` | 1 | 1 | 1 | 1 | 10 |
| `x13-e2`: string literal in `Terminal.Main.outro` | 1 | 1 | 1 | 1 | 15 |
| `x13-e3`: new export of `Name` (146 importers), used in one | 2 | 2 | 1 | 1 | 18 |
| `x12-e7`: crash message in the generic `Prelude.head` | 1 | 6 (one per instance) | 6 | 1 | 12 |
| `x12-e10`: body of the widely used `canonicalToMLIRName` | 1 | 1 | 1 | 1 | 50 |
| `nl-e5`: new constructor of a type in `Compiler.Config` | 2 | 5 | 13 | 7 | 868 |

`nl-e1`'s output is byte-identical to the launching agent's own `nl-e1` build; that is not a clean build.
`nl-e5` was also built clean (328 modules, 589 units, 103.1 s) and its output **is byte-identical** to the incremental one. I did not build the other six edits clean.

**An accident worth knowing.** My first "nothing changed" run compiled all 328 modules, because my private `ECO_HOME` lacked the typed artifacts of the two local packages. `Details.elm:689-699` then discards every module entry. All 58,383 records and all 589 units were still taken, and the output equalled the cold build's. The later caches are keyed by content, so they survive the loss of the earlier ones.

## 6. What this says about the brief's hypotheses

- **H1** (cut off early if nothing changed) is not done today. A comment that moves no line gives a byte-identical `A.ecot`, and a comment that moves lines leaves every definition hash equal, so the needed facts exist right after signature inference (MEASURED above). An unchanged state file is detected (`SpecState.elm:1031`) but only the write is skipped.
- **H2, H3** describe what is missing. Loading and checking all records takes 2.5 s, and hashing all slices 1.9 s, whatever the edit.
- **Unit granularity adds a second-order cost.** One changed spec makes its whole unit be generated: `nl-e5` has 13 changed or new slices and generates 868 specs. That still took only about 0.14 s of generating, encoding and writing (rows of `self/nl-e5.log`, on a loaded machine), so it is negligible next to the fixed cost.

## 7. Limits

- `slicesDump` was on in the incremental runs. It has no part in the stamp, and outputs equalled those of clean builds without it.
- "Translated" is inferred from new or changed hashes in the state file. The counts agree with `live - taken` in every `STATE` line.
- I did not test: a changed type alias or record field, an edit that removes a B function, a cyclic definition across modules, dev mode, or the C++ back end's own caches.
- Phase times are from single runs of the launching agent, not repeated by me.
