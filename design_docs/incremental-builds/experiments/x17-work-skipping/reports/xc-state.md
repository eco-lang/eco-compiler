# xc-state: reading the state file by need

P machine (Xeon 6521P, 24 CPUs, 15 GB), rebased source generation (base md5 `2024cba491df`), compiler `p/bin/c3`, one run each. Below 0.3 s a difference in wall time is noise. The machine was shared with other tracks. M = measured, R = read in the source, E = estimated.

## 1. Result

1. **Only step (a) is built: nodes by need. It takes `nl-e1` from 10.03 s to 9.44 s (M).** The seven measured edits gain 0.24 to 0.82 s, and all seven go the same way. The three widest (`x13-e5`, `x13-e4`, `x12-e4`) gain 0.24, 0.31 and 0.82 s, so the first two are at the noise limit.
2. **The 4.5 s are mostly still there.** Load, work loop and registry passes of `nl-e1` go from 4.21 s to 3.73 s on this run (M). The gain is all in the work loop (0.70 to 0.18 s). Load (2.23 / 2.24 s) and registry passes (1.28 / 1.32 s) do not move. They need steps (b) and (c), which are **not built**.
3. **The hoped-for 0.3 to 0.4 s is too low for this file format.** A probe reads the records of all specs, then only the rows and nodes `nl-e1` needs: 0.66 s (M), without giving SpecIds, filing or the registry passes.
4. **Loading by section would hardly help.** The specs `nl-e1` needs lie in 165 of 411 sections, but those hold 17.7 of 22.9 MB, 77 % of the bytes (M).
5. Correctness: no wrong output with `c3` in any test (section 4).

## 2. Times

Milliseconds, bit off -> on (M). "Rest" is wall minus the named phases; it includes start-up, parsing, type checking and output.

| Edit | Wall s | Load | Work loop | Registry | Checks | Rest | Nodes loaded (on) | Worked | RSS MB |
|---|---|---|---|---|---|---|---|---|---|
| `none` | 8.81 -> 8.32 | 2203 -> 2190 | 703 -> 167 | 1273 -> 1312 | 134 -> 8 | 4497 -> 4643 | 13,559 of 55,219 | 34 | 1,807 -> 1,722 |
| `nl-e1` | 10.03 -> 9.44 | 2228 -> 2240 | 702 -> 175 | 1277 -> 1316 | 134 -> 7 | 5689 -> 5702 | 20,329 of 55,223 | 6,938 | 1,987 -> 1,889 |
| `nl-e3` | 10.15 -> 9.40 | 2280 -> 2237 | 729 -> 174 | 1300 -> 1329 | 138 -> 9 | 5703 -> 5651 | 20,057 of 55,219 | 6,682 | 1,980 -> 1,877 |
| `x13-e9` | 10.74 -> 9.97 | 2271 -> 2264 | 722 -> 175 | 1303 -> 1315 | 139 -> 7 | 6305 -> 6209 | 22,698 of 55,218 | 109 | 2,054 -> 1,985 |
| `nl-e5` | 11.18 -> 10.48 | 2271 -> 2166 | 729 -> 174 | 1316 -> 1337 | 129 -> 7 | 6735 -> 6796 | 22,707 of 55,220 | 11,921 | 2,075 -> 1,980 |
| `x13-e4` | 16.77 -> 16.46 | 2344 -> 2277 | 3772 -> 3244 | 1808 -> 1863 | 143 -> 18 | 8703 -> 9058 | 26,860 of 55,221 | 14,769 | 2,007 -> 2,041 |
| `x13-e5` | 13.67 -> 13.43 | 2282 -> 2253 | 1270 -> 1032 | 1379 -> 1417 | 159 -> 122 | 8580 -> 8606 | 44,942 of 55,227 | 22,077 | 2,376 -> 2,346 |
| `x12-e4` | 37.95 -> 37.13 | 2234 -> 2191 | 7681 -> 7246 | 2421 -> 2620 | 153 -> 68 | 25461 -> 25005 | 37,718 of 55,219 | 21,469 | 3,906 -> 3,986 |

- `none` runs with the end-early checks off. With them on, an unchanged program ends in about 0.6 s and never reaches this code.
- Nodes loaded are the nodes in decoded form at the end of the last round. **Sections, rows and bytes are all still decoded with the bit on: 411 sections, 569,607 rows, 22.86 MB.** Unchanged sections were copied to the new file as bytes already before this work (408 of 411 for `nl-e1`).
- "Worked" is what the prototype's rounds look at in round 1. `nl-e1` redoes 96 specs but works on 6,938. I did not look into why.
- Even with no edit 13,559 nodes are loaded. By the rules in the code (R) these are constructors, specs with writes or an incomplete summary, specs that are not closed or whose section is not whole, and specs with a set variable in their type. I did not count the rules one by one.
- Of the 0.53 s that `nl-e1` saves in the work loop, 0.09 s comes back as "load nodes". Lambda homes save 0.08 s and the checks 0.13 s.
- Memory: peak RSS changes by -5 % to +2 %. The three wide edits show no clear gain.

## 3. What (b) and (c) could give

The probe (`load` bit 512) runs after the normal build has its answer, starts from the run as it was before the file was read, and drops its results.

| Edit | Probe ms | Sections | Section MB | Rows made | Nodes asked / decoded | Types alone |
|---|---|---|---|---|---|---|
| `nl-e1` | 657 | 165 | 17.7 | 85,841 | 6,937 / 6,898 | 5,549 |
| `nl-e3` | 648 | 148 | 16.9 | 80,992 | 6,681 / 6,647 | 4,992 |
| `x13-e9` | 721 | 112 | 15.7 | 96,937 | 9,463 / 9,454 | 2,773 |
| `nl-e5` | 835 | 232 | 19.7 | 132,769 | 11,792 / 10,815 | 6,230 |
| `x13-e4` | 935 | 215 | 19.1 | 156,681 | 14,743 / 14,203 | 7,088 |
| `x13-e5` | 1016 | 278 | 20.5 | 237,033 | 21,988 / 20,189 | 8,051 |
| `x12-e4` | 959 | 248 | 19.7 | 191,090 | 21,268 / 18,485 | 6,116 |

- `nl-e1`: records 0.16 s, key table 0.04, strings and rows of the 165 sections 0.24, making 85,841 of 569,607 rows 0.12, 6,898 nodes 0.08.
- The 0.24 s falls away only if rows and strings can be reached one by one instead of by section. That is a further format change.
- Nodes decoded are fewer than asked for. The missing ones should be new specs with no record; I did not separate them from failed decodes.
- E: with (b) alone, load plus work loop of `nl-e1` go from 2.4 s to about 1.0 to 1.2 s (0.66 s, plus 0.3 s for outside keys and load checks, plus registry entries). With (c), the registry passes go from 1.3 s to perhaps 0.4 to 0.6 s. Together **about 2 s of the 9.4 s**. The (c) part has no measurement behind it.

## 4. Correctness (all M, bit on)

| Test | Result | Was work skipped? |
|---|---|---|
| 27 edits | 27 of 27 have the md5 of the full build | 24 show rounds with part of the nodes unloaded. `x12-e6`, `x12-e9`, `x13-e1` give the base program and end early, so they do not test this work |
| Clean build | right md5 | - |
| 113 small programs, end-early off / on | 113 / 113 same | all skip; in 66 some nodes stay unloaded, in 47 all get loaded |
| 24 `holes` programs of `we-front`, off / on, as they are | 24 / 24 same | only 6 leave nodes unloaded |
| `test/relations`, both ways | 114 of 114 same | no give-ups |
| 250 random programs | 250 same | all skip; in a rerun of 60 of them some nodes stay unloaded in 36 (3,519 of 4,469 loaded) |
| 150 random programs with imports | 150 same | 139 skip; the other 11 did not change the program and ended early |
| 90 random write-back chains (3 sets of 30, 180 comparisons each) | all same | - |
| State file after a random chain, against a clean build | 30 of 30 equal byte for byte | - |
| Workload chain `nl-e1`, `x13-e9`, `nl-e5`, `x13-e4`, `x13-e4` taken back | 5 of 5 right; both large entries (22,862,244 and 23,816,192 bytes) equal those of a clean build | 13,647 to 26,868 of about 55,220 nodes loaded; 396 of 411 sections copied in the last step |
| Full back half from a part-loaded graph (`nl-e1`, `x13-e5`, `pm` 0) | 2 of 2 right | the short work loop (0.18 s for `nl-e1`) shows that nodes were left out; there is no direct counter |

The small programs are weak tests of this feature; the 24 workload edits are the strong ones.

With the bit off, `c3` was run on `none` and the seven edits of section 2 only: all right.

**A bug found on the way:** the first version crashed on 108 of 113 small programs and gave 2 wrong outputs. `reachableSpecs` read references from the node, so an unloaded node counted as naming nothing. This is the "not loaded read as absent" error the task warned of, and two programs did get a wrong output without a crash. The references now come from the record.

## 5. The blockers

| Blocker | State |
|---|---|
| Witnesses read 131 sections | Gone. `xa-rebase` removed them, `choose` takes types and constructor shapes only (R) |
| `chooseWith` looks at every node for constructors; `aliased` for bare aliases | Solved for nodes: `look` in the record says "must be read" or "bare alias of spec n". Constructors are always loaded |
| Bulk install decodes every node | Solved: the sentinel `Mono.notLoaded` stays, with the completed type in the registry |
| Lambda homes walk every node | Solved: `held` and `params` in the record, `LambdaHome.planByNeed` (homes and completeness 145 -> 70 ms) |
| Registry wants the type of every spec (filing, merge, symbols) | **Not solved.** All type rows are decoded. Needs key and name hash alone to do for unloaded specs, and a loader in the solver state for a hit; `Engine` cannot import `SpecState`, so it must be passed in as a function |
| Merge of specs with the same name | **Not solved.** 1,344 merged specs mean about 2,700 types in every build unless their hash is stored (it is -1 now) |
| SpecIds by loading all specs in file order | **Not solved, but not a hindrance to (a):** all specs still get ids. For (b), ids can be given from the records without rows (R) |
| Custom types unioned over all sections | **Not solved.** Must be limited to the types that are loaded, along with the comparison of the choices |
| Symbols, member origins, name tables, record lists | **Not solved.** 404, 147, 78 and 187 ms, all over the whole program |

"Not loaded" is a state of its own. The accessors `fetch`, `refsOf`, `heldOf` and `aliasOf` load or crash when a record is missing, and `Partial.loadedOnly` crashes if a sentinel would be worked on. A direct pattern match on a node elsewhere is **not** guarded by the type system; the bug above was of that kind.

## 6. What a production version needs

| Topic | Needed |
|---|---|
| Type safety | A type of its own for "not loaded" in the node array instead of a sentinel node, so the compiler finds every reader |
| Format | Version 9 (four new fields per record, length in front of strings and rows). Old files must count as absent, as today. For (b): rows and strings that can be reached one by one |
| Fall-backs | Full build after a give-up loads all nodes first (built). For (b)/(c): load everything on any irregular case, with a printed counter |
| Damaged file | Now a record that cannot be read crashes the build. It should drop the state and build in full; so records must be checked before the first use, or the build restarted |
| Invariants | New rows: an unloaded spec is never read as absent; the summary in a record equals what its node gives; a spec with open variables, writes or a constructor is always loaded |
| Tests | A check mode that loads every node and compares the summaries; the relations suite and random chains with the bit on; small programs large enough to leave nodes unloaded; a forced give-up |
| Clean-up | Remove the probe (`probeNeed`, `IndexOnly`, `Contribution.Probe`, `runProbe`) |

**Recommendation:** do not ship (a) alone for its 0.6 s. It is the base for (b) and (c). Before building them, test whether symbols and record lists (0.6 s) can work from stored values, since the estimate for (c) rests on that.

## 7. Not verified

- (b) and (c): nothing built; the gain is an estimate.
- A real give-up followed by the full build, with the bit on: none occurred in the workload edits. `pm` 0 tests the same loading step, not the give-up itself.
- Damaged or cut-off state files with the bit on.
- The other 20 edits with the bit off and this binary.
- The rule-by-rule reasons for the 13,559 nodes.
- No gate of the project was run; only the native compiler was tried, no JVM and no Stage 1.
- Every time is one run.

## 8. Files

- Source `p/src` (`p/src/README`: switch and commands), changes `CHANGED.md`, binary `p/bin/c3`.
- Logs `p/log/c-*`, `p/log/d-*`, `p/log/ch-*`; results `C1.out`, `C2.out`, `D1.out` to `D3.out`, `E1.out`, `t-*.out`. The logs of `c1` are superseded.
- Caches and small-program folders were deleted; `batch.sh c3 x base:base` makes the caches again (about 2 minutes).
