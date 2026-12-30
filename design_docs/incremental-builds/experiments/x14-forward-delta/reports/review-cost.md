# Review of DESIGN.md: costs and staging

Reviewer track `review-cost`, 2026-12-27. Marks: MEASURED (I ran it), READ, ESTIMATE, ARGUED. "busy" is the number of busy CPUs in the 5 s before a build. All my
builds ran under `/tmp/ic/heavy.lock` on the i5-12600H with 12 CPUs. While looking for load I saw the section headings of `/tmp/ic/review-sound/REPORT.md`; I used nothing from it.

## 1. Verdict

**The end point is believable. The path to it is not costed, and its middle can be slower than today, for one of the reasons S15c was.**

- *Forward bookkeeping* is cheap: the design is right that this part of S15c is cured, for edits that stay inside it.
- *Producing* the stored facts for the whole program is not cured. It still costs about 13 s (MEASURED today, section 4). The design pays it in the first build, which it lists only as an open question, and,
  as far as I can see, in **every bail-out**, which it calls cheap.
- With that cost, stage 3 beats stage 0 only if more than about 59 % of builds avoid a bail-out (ESTIMATE). The single test with which stage 3 starts held for 9 or 10 of 21 edits, fitted afterwards.
- Stage 0 is real and better than claimed. It should ship now.

## 2. Stage 0, rerun

MEASURED, `ab.py`, log `ab.txt`. Alternating order, both caches filled by the compiler that uses them, one unrecorded warm-up pair before.

| Build | Pairs | `eco-cur`, mean (range) | Prototype, mean (range) | Gain |
|---|---|---|---|---|
| Optimized, no change | 5 | 18.02 s (17.93 to 18.19) | 16.49 s (16.43 to 16.58) | **1.53 s** |
| Optimized, `nl-e1` applied and taken back | 4 | 18.32 s (18.09 to 18.64) | 16.56 s (16.40 to 16.68) | **1.76 s** |
| Development mode, no change (`abdev.py`) | 3 | 13.24 s (13.07 to 13.47) | 12.06 s (12.01 to 12.16) | **1.18 s** |

- Busy before each build was 0.05 or less, but for two builds of `eco-cur`: 0.66 (`e1-fwd0`) and 0.84 (`e1-rev3`). Both are below the limit.
- Every pair gave the same bundle. The optimized ones equal `/tmp/ic/base/nochange.mlir` and `/tmp/ic/base/nl-e1.mlir`.
- The gain is where it was claimed: contributions 1.0 to 0.6 s, global optimization 2.5 to 1.5 s.
- I read the patch. The cached print is equivalent as long as a layout key is its own layout key, which I did not test. The test suites have not been run on it.

## 3. The estimates of each stage, line by line

From `/tmp/ic/base/nl-e1.log`, seconds, for `nl-e1`.

| What stays | Seconds |
|---|---|
| Dependency check, parse, typed graphs, ids, pre-mono (0.053 + 0.173 + 0.689 + 0.390 + 0.353) | 1.66 |
| Set-up, signatures, state file load, work loop, reachable specs, state file write | 4.21 |
| Not in a phase | 0.08 |
| Code generation that visits every unit: unit plan 0.146, trailer 0.230, lookup 0.221, replay 0.341, rest 0.051 | 0.99 |
| Code generation tables | 0.30 |
| **Sum** | **7.23** |

### Stage 0: "17 s, perhaps 14 to 15 s"

17 s is now 16.5 s. The two further items the table names do not reach 14 to 15 s. By the profile in `alternatives/REPORT.md` 7.2, the number search is 2.4 % and the purity analysis 0.3 %
of the build, together about 0.5 s. So stage 0 as written ends near **16 s** (ESTIMATE). The report's "2 to 4 s" more also counts remembering layout keys and *storing contributions, names and slice hashes with the record*. That storage is stage 2 and 3 work.

### Stage 1: "about 0.5 s"

Plausible, but only with a new position-free hash made when a module is compiled. The definition hashes that exist today are known only after typed graphs, ids, pre-mono passes and signatures, about 2 s in. The document does not say which it means. It should also say that this catches 2 or 3 of the 27 corpus edits.

### Stage 3: "about 7 s"

7.2 s is the *floor*: every decision has an incremental form and the engine costs nothing. To it come:

| Added | Seconds | Source |
|---|---|---|
| Bookkeeping and rebuilding | 0.3 | `scale` table, ESTIMATE |
| Writing the store (about 3.7 MB for this edit) | under 0.1 at the calibrated rate | ESTIMATE |
| Contributions. They come *before* "settles to slices", so by its own wording stage 3 does not skip them | 0.6 after stage 0 | log, `ab.txt` |
| Types, merging and workers, if solved in full | up to 1.5 | `scale` section 7, left out of DESIGN.md |

So **7.5 to 9.7 s** for `nl-e1`. The 7 s seems to be the estimate of the middle cutoff in `alternatives` (6.5 to 7.5 s), which is for edits where no decision changes. About 1.4 s of stage 0's gain disappears in stage 3, since both act on the same passes; the savings do not add up.

### Stage 4: "about 3 to 5 s"

- Everything on demand, including typed graphs and ids: 1.5 s of fixed parts, plus 0.3 s of tables unless they become incremental, plus 0.3 s for engine and rebuild. About 2 to 2.5 s.
- With typed graphs, ids and pre-mono passes as today: 1.4 s more, 3.3 to 4 s.
- With decisions solved in full: up to 5.5 s. Edits such as `x13-e5` and `r1` add 1 to 2 s.

The range is fair for small edits. It is not an upper bound for "most edits". The `scale` report's fixed 2.7 s leaves out about 0.8 s: tables, unit plan, writing the state, output, time outside phases.

**A cost nobody listed: the state file cannot be read by spec.** A section holds all specs of one home module over shared string and row tables, and the whole section is imported (READ, `SpecState.elm`, `fileSection`, `importRows`).
The `scale` estimate charges 0.043 ms per node needed. I listed the home sections of exactly those nodes (MEASURED, `ring/sections.py`, output `ring/sections.txt`):

| Edit | Nodes needed | Sections | Share of the file | Load at today's rate | Charged in the estimate |
|---|---|---|---|---|---|
| `x12-e1` | 225 | 28 | 25 % | 0.6 s | 0.01 s |
| `nl-e3` | 95 | 15 | 36 % | 0.9 s | 0.004 s |
| `nl-e1` | 536 | 14 | 29 % | 0.7 s | 0.02 s |
| `nl-e4` | 1,498 | 45 | 44 % | 1.1 s | 0.06 s |
| `nl-e5` | 1,645 | 77 | 58 % | 1.5 s | 0.07 s |
| `x13-e5` | 6,768 | 177 | 72 % | 1.8 s | 0.29 s |

(The load is an ESTIMATE: 2.5 s times the share.) The cause is `List` (3.7 MB of 21.8), `Dict` and `Bytes.Decode`: nearly every edit needs a few of their specs. So stage 4 needs a new format, with nodes readable one by one or sections split by output unit. That belongs in 5.3.

### Remaining items I was asked about

- *Bundle assembly* is negligible (3 ms, write 16 ms). *Replay* (0.34 s) and *lookup* (0.22 s) are not, and "fragment lookup by key" does not remove them: the bundle and the trailer need the record of every unit.
- *The descriptor pool*: 0.23 s of trailer generation stays in every build unless it is kept by unit.
- *The unit's other specs* are counted in `scale`'s "Nodes" and "Rebuild", at average cost per spec. This is sound apart from the load above.
- *Memory* is not mentioned. Warm builds peak at 2.4 to 2.5 GB today (MEASURED). Stages 2 and 3 hold the full program and the store.
- *Disk*: the project's `eco-stuff` is 95 MB (MEASURED). The store adds 72 to 77 MB for each compiler and mode, and more if a generation is copied for crash safety.

## 4. The costs S15c did not foresee, tested against this design

S15c was estimated at 16 to 18 s, from 24.0 s, by subtracting the passes it would skip and allowing "0.5 to 1 s for the second file". It measured 42.5 s against 26.6 s (READ, plan 05).

| Unforeseen cost in S15c | This design |
|---|---|
| Reading a 42.7 MB file whole | **Cured** for small edits: 3 to 14 MB, by page. Elm rates were measured on the real store |
| Digests of every spec, on each build | **Cured on the forward path. Not cured in a first build or after a bail-out** |
| Comparing and assembling over all specs, in each round | **Cured** for finding what changed. Solving is not costed: the engine takes new values from the edited build's dump |
| Whole rounds repeated | **Answered in principle** by order of stages. Not tested in Elm |
| Writing the file, 2.2 s | **Mostly cured**: 0.5 to 10 MB for the edits below `x12-e4`, whose index is nearly all rewritten |
| Falling back to a full build: `nl-e5` took 79 s | **Not cured, and not mentioned** |
| Rates of parts taken as the rate of the whole | **Repeated**, see below |

**Digests today.** MEASURED (`exp2.py`, `e2/dig-128.log`, busy 0.03, one run): with `test.loopCheck` = 128 representation takes 10.1 s instead of 2.0, inlining 1.4 instead of 0.8 and global optimization 6.6 instead of 2.4.
That is **12.9 s** for digests and mentions of the whole program, which agrees with the 14.4 s in the plan. That switch also makes rows for a text dump, so a purpose-built form may be cheaper; nobody has shown how much.
(The build's total, 61 s, says nothing, since the state file is not used with that switch.)

**Micro-rates against integrated rates.** The calibration encodes 1 MB of integers in 5 ms. The real state file takes 4.8 s for 21.9 MB in the clean build, 220 ms a MB. It decodes shards at 10 ms a MB; the real state file loads at 114 ms a MB.
The work differs (the state file interns types and hashes), so these are bounds and not predictions. For `nl-e1` the factor does not matter: 0.5 MB of shards would cost 0.05 s. For writing 72 MB it is the difference between 0.4 s and 16 s.

**The bail-out.** The document says it "costs little", because deciding to bail out is cheap. But today's path makes no facts. After it, the store describes an older program. There are three ways out: make all digests again (about 13 s plus the write),
drop the store and let the next build pay, or keep the old store and compare the next build with the older program, which will often bail out again. The document must choose. With the first, for a floor of 7.6 s, a stage 0 build of 16.6 s and a bail-out of 29.5 s (ESTIMATE):

| Builds that avoid the bail-out | Mean |
|---|---|
| 9 of 21 (43 %), the loosened single test | 20.1 s, slower than today |
| 10 of 21 (48 %) | 19.1 s |
| 59 % | 16.6 s, equal to stage 0 alone |

So the stop condition of stage 3, "coverage below half", would let through a stage that makes the average build slower.

## 5. First build, development mode, small projects

- **First build.** 96.4 s today (`cold.log`, busy 1.42). Add about 13 s of digests and 0.4 to 16 s of writing: **about 14 to 30 % slower** (ESTIMATE). The document mentions 14.4 s and 72 MB only as open question 3, without a total, and not in "The answer in short". It is not honest enough about this.
  The same is paid after every change of compiler or setting, because the cache is kept per stamp.
- **Development mode is not mentioned, and it is what users edit in.** MEASURED on the compiler's source, one run each, busy 0.03 or less: clean 68.1 s, no change 13.4 s, `nl-e1` 13.7 s. Lambda sets, struct returns and parameter splitting are off there (READ, `Config.elm:1055-1092`). There is less to gain, and several of the hardest decisions do not exist. All of the document's sizes are for optimized mode.
- **Small projects gain nothing.** MEASURED, two modules: 0.17 s optimized and 0.22 s in development mode with no change. Nearly all of it is outside the global phase. The store must cost them nothing, so there should be a size below which it is off.

## 6. Numbers in DESIGN.md against their sources

Correct as quoted: 18.3 and 18.8 s; 6 of 58,387; 2 of 589; GC 0.9 s; 1,027 of 56,094; 42.7 MB; 25 and 9.5 s; 1,421,471 and about 120; 171,691; 33 faults; 5,334; 137 and 10 units; 16 held, 4 wrong; 12 of 14 units; 0.06 s; Pluto; Salsa.

| Where | Problem |
|---|---|
| 1.2, 4.3 "misses nothing (M)" | Condition missing: the *new values* came from a clean build of the edited program. It is said only in 9.2. Earlier engine versions did miss units |
| 1.2 "0.14 to 0.42 s ... against about 25 s" | Not like for like: 0.14 to 0.42 s leaves out solving, merging, choosing workers and program facts, and rebuilding is separate. The 25 s was for an older compiler, in two rounds |
| 1.3 "3 to 5 s for most edits" | Does not say that this is after stage 4, or that up to 1.5 s of full solves is left out |
| 2, "Where the 18.7 s goes" | The rows add up to 17.8 s. Missing: 0.6 s inside monomorphization (set-up, signatures, state file write, assemble, checks), 0.12 s census, 0.08 s outside phases |
| 4.3 chains "ended equal to the start" | True, but 3 of the 38 steps were not equal to a clean store in between (merge ties at `x12-e4`) |
| 5.1 fact index 36 MB | 37.3 MB with support and reader lists (33.6 + 2.2 + 1.5). The parts as printed do not add up to 72 |
| 6, stage 0 "perhaps 14 to 15 s" | Not supported by the two items named: about 16 s |
| 6, stage 3 "about 7 s" | A floor presented as an estimate: 7.5 to 9.7 s |
| 6, "9 or 10 after loosening" | Correct and marked as hindsight, but the source also calls these two rows optimistic |
| 8, server, threads, dev mode | "At most 5 s", "worth more for clean builds" and "saves little alone" are estimates or arguments and carry no mark |

## 7. Order of stages, and what to cut

**Stage 0 and 1 first: yes.**

**Before stage 2, one cheaper and more decisive experiment: only make the store.** Write the facts and digests in Elm, in their final compact form, from an ordinary build. No engine, no comparison, no reuse. Measure the clean build, `nl-e1`, and a full path that must bring the store up to date (`x12-e4`). It needs items 1, 3 and 4 of 5.3 at most, and it tests the one cost of S15c that this design has not answered.
Suggested limit: 5 s added to a clean or bailed-out build. At 5 s stage 3 breaks even at about 36 % coverage; at 13 s, at 59 %. If the limit cannot be met, the design needs another way to refresh the store before anything else is built.

**Two more that cost little:**
- Count real edits. Take some tens of real commits or saves, and count how many bail out. The stop condition of stage 3 speaks of "ordinary edits", and no set of them exists.
- Replay the 21 edits in development mode, for sizes and coverage there.

**Stage 2's own limit is too loose.** The engine is predicted to take 0.15 s after `nl-e1`; stopping at 1 s allows a factor of seven. Use 0.4 s, and add limits for making the store and for refreshing it after a bail-out.

**Worst ratio of risk to gain: the typed-graph and id half of stage 4.** It saves at most 1.4 s. It needs new identities for globals and lambdas, and a split of the alias table, which touches everything downstream. **I would cut it.** The state file half of stage 4 is worth keeping: up to 3.8 s for load and loop, if the format is changed so that single nodes can be read.
Within stage 3, stop adding incremental forms when the next decision no longer removes many bail-outs.

## 8. What I did not check

- Whether digests can be made much cheaper. This is the most important open number.
- The cost of solving decisions key by key in Elm. Nothing exists to measure.
- The test suites on the prototype.
- My clean, development mode, small project and digest builds are single runs.
