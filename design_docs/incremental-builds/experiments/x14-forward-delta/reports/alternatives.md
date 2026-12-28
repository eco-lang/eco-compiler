# Alternatives to a full delta-driven global phase

This report tests six cheaper or different ways to shorten a warm rebuild of a large Elm program with the Eco compiler. The
test program is the compiler's own source: 476 modules, 58,383 specs. (A *spec* is one definition at one concrete type.) A warm
rebuild takes 18 to 19 seconds, nearly all of it in the *global phase*, which runs over the whole program after the modules
are type checked. The output must be byte for byte what a clean build gives.

**Marks.** MEASURED: I ran it. READ: I read the code at the place given. ESTIMATE: arithmetic or judgement from measured parts.
ARGUED: a conclusion from code, not tested. QUOTED: a number from an earlier document in `/work`, not checked again.
"busy" is the number of busy CPUs in the 5 seconds before a build started. The brief's limit for a valid timing is about 1.5.
Load could still arrive while a build ran, so a low busy reading does not prove a quiet machine.

Paths are relative to `/tmp/ic/tree/compiler/src/` unless absolute. My scripts are in `/tmp/ic/alternatives/tools/`.

---

## 1. Results in short

1. **A cutoff in the middle is the best target.** In 22 of 27 test edits, the only definitions whose final form changed
   were ones that had been translated again. No other definition's code was affected by a changed decision. A build that recognised this could
   stop doing whole-program work after about 5.8 seconds. It would take about 6.5 to 7.5 seconds instead of 18.5 (ESTIMATE).
2. **A program-level cutoff is cheap and saves about 18 seconds, but only for edits that do not change the program.** It catches 1 to 4 of the
   27 edits, depending on where it sits. With parameter renames ignored it would catch 6. The output was in fact unchanged for 7.
3. **The fixed work contains avoidable work.** A prototype of about 40 changed lines saves about 1 second (18.2 to 17.2 s) with identical
   output on the unedited source and on three edits. The profile shows more of the same kind.
4. **A server or a heap snapshot saves at most about 5 seconds by itself**, and carries the most runtime risk. It is a later step, not an alternative.
5. **Threads are not available to Elm code**, and nothing that would provide them is built.
6. **Giving up whole-program decisions** does not remove the fixed work by itself, and it changes what "clean" means.

---

## 2. Baseline

MEASURED, warm build with no edit. The first column is from `/tmp/ic/base/nochange.log` (busy 0.03).

| Step | Seconds |
|---|---|
| Dependency check, parse and type check | 0.20 |
| Load typed graphs, assign ids, pre-mono passes | 1.36 |
| Monomorphization: set-up, signatures, state file load, work loop, reachable specs | 4.1 |
| Monomorphization: contributions, settle steps, merge, assemble, prune, names, checks | 3.8 |
| Representation | 2.1 |
| Inline and simplify | 0.8 |
| Global optimization | 2.6 |
| Census after optimization (only with `--stats`) | 0.12 |
| Code generation (1.9 of it for slice hashes) | 3.1 |
| **Total** | **18.2** |

My own no-edit build took 18.58 s (busy 0.16), and the edit `nl-e1` took 19.01 s (busy 0.05).

All 27 edits were built once each from the same warm caches (`tools/edits3.py`). Ten of the 27 builds ran with busy above 1.5, so
I use their outputs and counts but not their times.

---

## 3. Program-level cutoff

### 3.1 What the inputs are

The output is a function of these (READ, and in agreement with `/tmp/ic/passes/REPORT.md` section 7):

- the typed graph of each module (`.ecot`) and of each package, including type declarations;
- the compiler, its settings and the entry module;
- ports, the type of the program flags, and the program-wide table of kernel aliases (`Compiler/Monomorphize/Solver/DefFacts.elm`).

The output file itself must also still exist and be intact.

**Source positions do not reach the output.** READ: every location written is `Loc.unknown` (`GenerateMlir/Bundle.elm:88`,
`Backend.elm:741`, `TypeTable.elm:369`). MEASURED: the comment edits `x12-e9` and `x13-e1` give the same bundle as the unedited source.

**Parameter names did not reach it either** in the two edits that rename one (`x12-e5`, `x13-e8`): same bundle, MEASURED. I did not establish that this holds for
every local name.

### 3.2 What hashes exist

| Hash | Where | Changes with a moved line? | Available when |
|---|---|---|---|
| Module source, interface | `d.dat` | Yes / no | At once. There is no hash of the typed graph there (READ) |
| Bytes of `.ecot` | Computed on every load (`Builder/Generate.elm:832`), kept in the definitions file | Yes | After reading the files |
| Interface, signature and static hash of each definition | Definitions file | No. Parameter names are included | After load, ids, pre-mono and signature stage |
| "Every record of the state file was taken" | `SpecState.unchanged`, used at `Solver/Monomorphize.elm:686` | No | After the work loop. Today it only avoids rewriting the file |

### 3.3 How many of the 27 edits each cutoff catches

MEASURED by comparing the files each build left with those of the unedited build (`tools/analyze.py`).

| Cutoff | Position | Build would take (ESTIMATE) | Edits caught |
|---|---|---|---|
| A. All `.ecot` bytes equal | After type checking | 0.4 to 0.5 s | 1: `x13-e1` |
| B. No definition hash changed, added or gone | After type checking, with a new hash per recompiled module | Same, plus compiling the edited module | 2: also `x12-e9` |
| C. As B, but only definitions the program uses count | Same, plus a stored list of used definitions | Same | 3: also `x12-e6` |
| D. Existing signal after the work loop | About 5.8 s in | About 6 s | 3: the same as C |
| E. As D, but comparing the content of re-translated records | Same | About 6 s | 4: also `x13-e7` |
| F. As E, with local names numbered in the hash | Same | About 6 s | 6: also `x12-e5`, `x13-e8` |

The seventh edit with an unchanged bundle, `x13-e3`, does change a function. The change disappears during code generation, so no cutoff before that catches it.

No cutoff was wrong: each edit that a rule would have caught did have an identical bundle.

The suite was chosen to stress the compiler, so it understates how often people rebuild with no change, or after a comment or formatting edit.

### 3.4 Cost and risk

A needs a small manifest: a hash of all inputs and the hash of the output. B needs a position-free hash per module, made when a module is compiled.

The risks are omissions:

- Type declarations must be in the hash. A declaration can change decisions while every function stays the same (`nl-e5` is the nearest example).
- The kernel alias table and the settings must be in it.
- A build that asks for reports must not be cut off.

A and B are the safest items in this report, because their inputs are few and are known before any whole-program pass.

---

## 4. A second cutoff in the middle

### 4.1 The idea

After the work loop, the compiler knows exactly which specs were translated again. If what those specs tell the rest of the program is unchanged,
then every whole-program decision stands. Only those specs need the later passes.

### 4.2 How often it would hold

I compared state files and *slices* (`tools/analyze.py`, `tools/refine.py`). A slice is the set of hashes code generation takes of a function's final form
and of the facts it reads. If a slice is unchanged, no decision that matters to that function's code moved. All MEASURED.

| Question | Edits out of 27 |
|---|---|
| Strict condition: no spec new or gone, and each re-translated spec has the same references and the same types | 11 (4 of them change no record at all) |
| Every changed or added slice belongs to a definition that was re-translated | 22 (4 of them change no slice at all) |
| Something else changed too | 5: `nl-e5`, `nl-e6`, `x12-e4`, `x13-e4`, `x13-e9` |

The five exceptions:

| Edit | What it does | Changed slices outside the re-translated definitions |
|---|---|---|
| `nl-e5` | New constructor in a type | 9 of 13 |
| `nl-e6` | A lambda before a sibling | 1 of 5 |
| `x12-e4` | New field in a widely used record | 3 of 1,397 |
| `x13-e4` | Changes a function with many callers | 3 of 162 |
| `x13-e9` | A lambda in a small function | 1 of 1 |

Two limits of this measurement:

- The match is by definition name, not by exact spec. A change in another instance of the same definition would be counted as "own".
- The table says what was true *afterwards*. A compiler must decide it beforehand, from the contributions.

Earlier work measured the contributions for 15 edits (QUOTED, part 05 of the plan): nothing changed for 6, only one to five new closures for 7, and more for 2.

So the strict condition is too narrow. The useful condition is this:

> **Every key that a changed contribution touches is either new to the program, or ends with the same combined value as before.**

A key is a type, a lambda-set member, a constructor name, or a global. A key that is new has no old contributors, so nothing old has to be read to
decide it. For an old key, an added contribution that the union already holds changes nothing. A removed one needs a count of how many specs contribute it.
The condition covers a new helper function or a new lambda. When it fails, the build continues as today.

I did not measure this refined condition directly, because the state file does not hold contributions. The two results above bracket it:
at least 11 edits and at most about 22 (ARGUED). Edits that remove something, such as `x13-e5` and `x13-e6`, are the uncertain ones.

### 4.3 What each pass would need

READ for what a pass reads (my reading together with `/tmp/ic/passes/REPORT.md` section 2). ARGUED for the size of the change.

| Pass | Can it take "these nodes, plus old decisions"? | What must be stored | Can it be read for the affected specs alone? |
|---|---|---|---|
| Contributions | Yes, it is a map | Contributions of each spec, including the three run tables that `Contribution.Part` lacks | Yes, for old and new contributions of the changed specs |
| Settle steps | If no old key is touched, the old result stands | Settled type of each spec; set of known keys | Yes |
| Merge | Only if no changed or new spec joins or leaves a class | Class and representative by (global, settled type) | Yes, by key |
| Prune and live set | Recompute on integers | References of each spec | No, but it is small |
| Names | Yes for new specs, plus a clash test | Symbols | Needs an index of all symbols |
| Representation | Already split into `choose` and `Representation.run plan` (`Pipeline/Steps.elm:507`). The easiest pass | The plan, a few thousand types | The plan is read whole; it is small |
| Inline and simplify | Yes, `optimizeNode` works on one spec. `LoopCheck.hidden` already tests that this needs only copied bodies and summaries | Summary and "recursive" bit of each spec; bodies that can be copied | Yes |
| Global optimization | Mostly maps. `AbiCloning` needs the closures of a member; call staging needs three facts of each callee | Closures by member, callee facts, uniqueness by global | Yes, by member and by global |
| Struct returns, split parameters | Only if the facts of the changed specs are equal | Rows of the two tables | Yes. If not equal, solve again: 12 ms today for both |
| Slices | Yes, a map | Old slice hashes and facts of referenced specs | Yes |
| Units | A unit is emitted whole, so its other specs are needed in final form | Final form of each spec, or emitted code for each function | Yes, by unit |
| Type descriptors, trailer | Unchanged if no new type; otherwise a union | One list per unit | About 0.24 s as today |

The size of the needed set is decided by the *unit*, not by the edit. MEASURED: 23 edits changed a slice. In 21 of them the units that missed the
cache held 10 to 868 specs. The other two were `x13-e5` (3,162) and `x12-e4` (22,455). Four edits missed no unit.

### 4.4 What it would save

- Before the cutoff: 5.8 s (MEASURED parts, summed, including 0.14 s outside any phase).
- After it: the changed specs, their units, a state file write (0.13 s), the trailer (0.24 s) and the bundle. ESTIMATE 0.7 to 1.7 s.
- **Total 6.5 to 7.5 s, a saving of about 11 to 12 s**, for the edits where the condition holds.

After that, the state file load (2.4 to 2.5 s) and the work loop (1.3 s) are the largest parts left. They need random access to stored facts, which is another track's subject.

### 4.5 Why this is not the attempt that failed

An earlier attempt (S15c) was correct but slower, 42.5 s against 26.6 s (QUOTED). It kept facts for every spec in one 42.7 MB file, made digests of every spec, and
repeated whole rounds. This cutoff asks one question once. If the answer is no, it does the ordinary work. It must avoid the same traps:

- the store must be readable by key;
- only changed specs may be hashed;
- there must be one round, not many.

If reading the stored facts costs more than about 1 s, much of the attraction is gone. That is the first thing to measure.

### 4.6 What can go wrong

- **A missed channel gives a silently wrong program.** The passes report lists 13 channels between specs, among them constructor cells keyed by a bare
  constructor name, "exactly one spec matches" tests, and the change of a bucket count.
- **Changing the "recursive" bit of an unchanged spec** when an edit adds a call. The call graph must be checked on integers in every build.
- **Declarations.** If any type declaration changed, take the full path. That costs `nl-e5` and `x12-e4` and removes a class of errors.

A good safeguard exists already: run the full path as well, in a test mode, and compare every decision and the bundle on the 27 edits.

---

## 5. A living process, or a snapshot of the heap

### 5.1 What changes since experiment X8

X8 found a gain of at most 0.3 s, since no monomorphization result could be reused (QUOTED). Now results do not depend on order, and a state file exists.

A process that stays alive would save loading and installing:

| Part | Seconds (MEASURED) |
|---|---|
| Typed graphs, ids, pre-mono | 1.36 |
| State file load | 2.5 |
| Part of the work loop that installs records | up to 1.3 |
| **Upper bound** | **about 5** |

The other 13 s are whole-program passes that would run again. So a server is worth about 5 s alone. With the cutoff of section 4, it would address most of what is left.

X8's other costs still stand (QUOTED): about 0.3 s for a collection between builds, a leak of about 1.2 MB for each edit, and 5 to 11 GB if nothing is released.
There is also a new correctness problem: a long-lived process can differ from a clean build because of state left over from an earlier build.

### 5.2 Is a mapped snapshot plausible?

**In favour** (READ):

- Heap pointers are plain addresses below 2^43. The heap base is probed in fixed steps (`PlatformVirtualMemory_posix.cpp:24-69`), so it is in practice the same in each run.
- The runtime already has spaces for heap objects outside the collected heap that no collector traces: `PermanentSpace` and `SnapshotSpace`. An image there would need no
  mark bits or block tables.

**Mapping is cheap.** MEASURED with a small C program, 600 MB image, file already in memory, busy about 12 (so only an indication):

| Operation | Milliseconds |
|---|---|
| Map at a fixed address | under 1 |
| Read 5 % of pages at random | 11 to 14 |
| Write one word in every page | 310 to 320 |
| Write the image file | 240 |

**Against** (READ and ARGUED):

- A closure holds the address of its code. The executable is loaded at a random address, so closures must be relocated or kept out of the image.
- Objects can point to permanent constants and kernel singletons. These must be inside the image or at fixed addresses.
- The data must be copied out of the heap after each edit, or the image grows.
- If the address range is taken, the compiler must fall back to decoding.
- An image depends on the exact compiler build and on object layouts.

A snapshot of plain data is plausible. A snapshot of the whole old generation is not worth trying. Neither was built.

---

## 6. Parallelism

**Elm code has no threads today.** READ: `HEAP_007` allows one mutator per process. The compiler's `forkIO` is `Process.spawn` (`Utils/Main.elm:1561`), which takes
turns on one thread. `/work/design_docs/multi-threaded-eco` is a design exploration dated 2026-10-22, and none of it is built. Its decided direction is
one heap per thread, with messages between them.

Phases that are maps over specs, with their share of a build:

| Phase | Seconds |
|---|---|
| Decode and import state file sections | about 2 |
| Contributions | 1.0 |
| Facts, and rewriting nodes for representation | about 1.5 |
| Inline and simplify (without the call graph) | about 0.5 |
| Most of global optimization | about 2 |
| Slice hashes | 1.9 |
| **Sum** | **about 9** |

ESTIMATE from the phase times and the profile. With four threads and free data sharing, 9 s would become about 2.3 s, a saving of up to 6.7 s.

Sharing is not free under the chosen model. The nodes would have to be copied between heaps, and decoding a similar volume from the state file costs over 2 s today. The shared-memory tier
of the design would avoid this, but it is the largest part to build. Worker processes have the same copying cost, plus start-up.

The same maps are exactly what sections 4 and 7 make small. If the cutoff works, there is little left to run in parallel for an ordinary edit. Parallelism would still help clean builds.

---

## 7. Making the fixed work cheaper

### 7.1 Where the time goes

**Garbage collection is not the problem.** MEASURED from the runtime's own statistics: 0.90 s of 18.2 s (4.9 %), for about 39.5 GB allocated.

A sampling profile of a no-edit build (4,050 samples; busy 2.4, so shares only):

| Kind of work | Share |
|---|---|
| Elm code of the passes | 43 % |
| Dictionary, hash table and array operations | 21 % |
| Other runtime functions | 12 % |
| Hashing in the runtime | 6 % |
| Garbage collection | 6 % |
| C library and kernel | 6 % |
| Strings | 4 % |

Allocation is mostly inline in compiled code, so its cost is hidden in the first row and I could not separate it.

### 7.2 Avoidable work, by phase

Shares are inclusive and of the whole build, MEASURED by the profile. They overlap and must not be added up.

| Where | What | Share |
|---|---|---|
| Global optimization | `AbiCloning` renders a fingerprint of every closure, but reads it only when two closures share a group. Nested closures are rendered several times | 4.8 % |
| All phases | `Mono.normKey` walks a type to find its layout key each time it is looked up. The result is not remembered | 5.6 % |
| Contributions | Collecting custom types looks up every expression's type again, mostly through `normKey` | 4.4 % |
| Prune | Every type of every node is searched for unresolved number variables, including in nodes that came unchanged from the state file | 2.4 % for the walk of nodes |
| Settle steps | Five passes over the registry. On a build with no change they repeat the last build's result | 3.2 % |
| Names | Hashes the key of every spec again | 3.0 % |
| Representation | Rewriting nodes for erased types | 3.4 % |
| Slices | Hashes every function again to find that 0 to 4 changed | 6.0 % |
| State file load | Reading and importing sections, 58,383 records | 6.7 % |
| Constant hoisting | A purity analysis whose result has no effect in this mode (from the passes report) | 0.3 % |

### 7.3 Prototype

I changed two places in a copy of the compiler (`/tmp/ic/alternatives/opt/lazy-fingerprint.patch`):

1. The fingerprint is computed only when a second closure joins a group, and is kept with the group.
2. `layoutMapMember` first looks a type up as it is, and normalizes it only if that fails.

MEASURED (`tools/ab.py`, `tools/optedits.py`):

| Build | Original | Prototype |
|---|---|---|
| No edit, quiet runs only | 18.21 s (busy 0.03), 18.58 s (0.16) | 17.15 s (0.03), 17.42 s (0.84) |
| Contributions | 1.0 s | 0.6 s |
| Global optimization | 2.6 s | 1.5 s |
| Bundle, no edit | `64fc28ca7cfbea49` | identical |
| Bundle, `nl-e5`, `x13-e5`, `x12-e10` | – | identical to the original's |

Prototype builds of those edits took 17.05, 18.7 and 16.71 s (busy 0.01). The original's timings for the same edits were mostly under load, so I do not compare them.

The gain is about 1 second, 6 %. Three rounds were run; the rest were discarded because of load. The test suites were not run. A cold build also gains, but I did not measure how much.

**What more is possible.** Remembering layout keys, skipping the number search for nodes from the state file, and storing contributions, names and slice hashes with the record
could together save another 2 to 4 s (ESTIMATE). The last three are also what section 4 needs stored, so that work would not be lost.

---

## 8. Coarser choices

QUOTED from experiment X3, run time cost of the restrictions on the compiler itself:

| Restriction | Run time |
|---|---|
| Inline only within a package | +4.9 % |
| Decide staging within a module | +0.1 % |
| `AbiCloning` within a module | +2.9 % |
| All together | +11.9 % |

- **Time saved by itself: little** (ARGUED). The restrictions make fewer specs depend on each other. They do not stop the passes from walking the whole program. They only
  pay together with a compiler that skips work.
- **What "clean" would mean.** A clean build *of the same mode* would still have to be identical, and that can be kept. The output would not be identical to today's optimized
  output. If the restricted form is only for dev mode, users develop with different code from what they ship.
- **True separate compilation** would also need a rule for generic functions, whose instances belong to no single module. That is a different compiler design.

Restricting staging to a module costs almost nothing at run time and removes one cross-module channel. It is worth considering whatever else is chosen.

---

## 9. Ranking

"Saves" is for a build where the item applies. Effort is relative.

| Rank | Item | Saves | Applies to | Effort | Risk |
|---|---|---|---|---|---|
| 1 | Prototype of section 7.3 | 1 s (MEASURED) | Every build | Very small; written | Very low |
| 2 | Program cutoff A and B | about 18 s | No change, comments, formatting | Small | Low |
| 3 | More of the same as 1 | 2 to 4 s | Every build | Small to medium, in steps | Low |
| 4 | **Middle cutoff** | 11 to 12 s | Between 11 and about 22 of 27 edits | Large: a keyed store and a partial form of about 10 passes | Medium to high: a missed channel miscompiles silently |
| 5 | Cutoffs D to F, after the loop | about 12 s | 3 to 6 of 27 edits | Small | Low, if declarations are hashed |
| 6 | Module-scoped staging | About 0 alone | – | Small | Low, but changes output |
| 7 | Snapshot of plain data, or server | up to 5 s | Every build | Large, in the runtime | High |
| 8 | Threads | up to 6.7 s in theory | Every build, also clean ones | Very large | High |
| 9 | Restricted dev mode | Little alone | Dev mode | Medium | Low for correctness; the output differs |

The ranking is by gain per unit of risk and effort. By gain alone, the middle cutoff is first for real edits.

**What combines**

- 1, 2, 3 and 5 combine with everything.
- 5 is the first step of 4: the same place in the code, with the simplest form of the condition. If 4 is built, 5 is its special case "nothing changed".
- 3 prepares 4 if the stored contributions, names and slice hashes are readable by key.
- 7 becomes worthwhile after 4, as another way to remove the load. It competes with random access to the state file: only one of the two is needed.

**What excludes or devalues**

- 4 takes away most of the benefit of 8 for ordinary edits, and part of that of 3.
- 2 takes away most of the benefit of 7 for builds with no change.
- 9 and today's optimized output exclude each other.

**Recommendation.** Do 1 and 2 now. Then add 5, together with a check mode that compares with the full path. Then measure the refined condition of section 4.2 on the 27 edits from
the real contributions, and the cost of reading the stored facts by key, before deciding on 4.

---

## 10. What I could not settle

1. How often the refined condition holds when it is decided beforehand. I have bounds, not a count.
2. What reading the stored facts for a few hundred specs by key would cost. The whole of section 4 depends on it.
3. Whether local names can always be left out of the hashes. Two edits say yes; I read no proof.
4. How much of the time inside the passes is allocation.
5. Whether a snapshot of plain data would work with the runtime's permanent constants. Nothing was built.
6. How the edits people really make are distributed. The 27 edits are a stress suite.
