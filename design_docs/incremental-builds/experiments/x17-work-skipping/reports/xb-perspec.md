# xb-perspec: S2, deciding per spec and per pass

Marks: **M** measured, **R** read in the code or a log, **E** estimated. P machine, one run each, differences under 0.3 s are noise.
Generation: before the rebase, base md5 `25bdda214fc1`, 550 units. Do not compare with other generations.
"Parts" is parts-and-rounds (`pm` 128+4, never give up); "S2" is this track (`pm` 256+4). Both run from **one binary** (`s7`) and one base cache.

## 1. Answer

**S2 works on small and medium edits but is not worth adopting for wall time as built.**

- It redoes far fewer specs, but its late passes gain only 0.1 to 0.8 s. One edit of six (`x13-e9`, 0.8 s) gains more than the noise. (M)
- On the widest edit, `x12-e4`, its passes take about 7.5 s longer than parts, and then the build **crashes**. S2 has no give-up threshold, but it does not remove the need for one. (M)
- Reason: output is generated per whole unit. On `x13-e5`, 197 redone specs lie in 34 units, and those units hold 2,910 specs. Parts makes 2,911. Finding the 197 costs 1.85 s, because that search runs three times; rebuilding the units costs 1.28 s. (M)

## 2. Timed batch (M)

One lock hold, slice check off. Every output has the expected md5 except S2 on `x12-e4`, which has no output. Full build: 135.55 s.

| Edit | Parts wall s | S2 wall s | Parts: start / rounds s | S2: start / phase one / phase two s | Late passes after the start, S2 minus parts |
|---|---|---|---|---|---|
| nl-e1 | 11.46 | 11.14 | 0.96 / 0.87 | 1.03 / 0.37 / 0.23 | -0.27 |
| x13-e9 | 12.23 | 11.23 | 0.97 / 0.68 + 0.97 | 1.02 / 0.37 / 0.46 | **-0.82** |
| nl-e5 | 13.38 | 12.24 | 1.88 / 1.14 | 1.78 / 0.58 / 0.29 | -0.27 |
| x13-e4 | 19.14 | 18.73 | 1.26 / 2.19 | 1.23 / 1.27 / 0.68 | -0.25 |
| x13-e5 | 16.98 | 16.70 | 0.99 / 3.24 | 0.98 / 1.85 / 1.28 | -0.11 |
| x12-e4 | 55.83 | crashed at 64.03 | 3.44 / 7.33 | 3.39 / 10.28 / 4.53 | **+7.48** |

Use the last column, not the wall columns: where the wall gap is larger, the rest is in steps both schemes share (for example 1.14 s of wall on `nl-e5` against 0.27 s in the passes). `x13-e9` gains because parts needs a second round and S2 does not.

Specs and units:

| Edit | Parts: specs made / looked at / units | S2: specs redone in phase one | S2 phase two: specs made / units |
|---|---|---|---|
| nl-e1 | 142 / 2,043 / 3 | 6 | 136 / 2 |
| x13-e5 | 2,911 / 24,076 / 34 | 197 | 2,910 / 34 |
| x12-e4 | 22,840 / 37,590 / 147 | 1,715 | 22,499 / 141 |

## 3. Where the time goes (M, ms)

Phase one finds which specs and units change. Phase two rebuilds those units whole.

**Start (shared design)**

| Step | nl-e1 parts | nl-e1 S2 | x13-e5 parts | x13-e5 S2 |
|---|---|---|---|---|
| index: decode | 95 | 118 | 94 | 92 |
| index: names | 89 | 100 | 102 | 100 |
| graph | 268 | 304 | 267 | 271 |
| choices: witnesses | - | - | 14 | 13 |
| choices: facts | 51 | 52 | 63 | 62 |
| choices: decide | 418 | 422 | 410 | 405 |
| types | 28 | 28 | 26 | 27 |
| **total** | **958** | **1031** | **987** | **981** |

**Passes.** For S2 on `x13-e5`, phase one is the sum of its three iterations. A dash means the scheme has no such step or does not report it.

| Step | nl-e1 parts | nl-e1 S2 one | nl-e1 S2 two | x13-e5 parts | x13-e5 S2 one | x13-e5 S2 two |
|---|---|---|---|---|---|---|
| read and decode the store | - | 27 | 5 | - | 22 | 17 |
| choose | 28 | - | - | 98 | - | - |
| rewrite / tables after representation | 312 | 30 | - | 660 | 32 | - |
| read the stored views | - | 39 | - | - | 55 | - |
| inline | 39 | 16 | 27 | 338 | 109 | 168 |
| support and its inlining | - | 35 | 56 | - | 240 | 267 |
| liveness | 88 | 20 | - | 113 | 85 | - |
| wrap + member index | 109 | 44 | 36 | 714 | 515 | 352 |
| find readers of changed facts | - | 37 | - | - | 148 | - |
| stamp | 52 | 4 | 7 | 202 | 52 | 73 |
| annotate | 97 | 53 | 52 | 240 | 143 | 122 |
| cse + hoist | 31 | 7 | 12 | 182 | 58 | 80 |
| tables | 39 | 14 | 23 | 249 | 144 | 160 |
| settle | 46 | 39 | - | 88 | 107 | - |
| slices (and offers) | 30 | 2 | - | 355 | 130 | - |
| units | - | 5 | 11 | - | 10 | 39 |
| **total** | **871** | **372** | **229** | **3240** | **1851** | **1278** |

Which part dominates:

1. **Phase two is 1.28 s of S2's 3.13 s on `x13-e5`.** It has 5,032 specs with bodies and 13,038 stand-ins without a body. Its size depends on the changed units, not on the changed specs.
2. **Repeating phase one is the larger part, 1.85 s.** The passes run three times to add 6 specs (4 after wrapping, 2 after the last stage). Wrap + member index is 0.52 s of it.
3. **Many steps have a fixed cost.** With only 6 redone specs (`nl-e1`), annotate, member index, settle, readers and view reading still cost 0.21 s together.
4. **The start costs both schemes about 1 s.** Everything outside start and passes is roughly 9 to 16 s on the first five edits; neither scheme touches it. For comparison, the monomorphizer takes 5.6 s on `nl-e1` and 7.6 s on `x13-e5`.

A scheme that made the passes after the start free would save at most 0.87 s of 11.46 on `nl-e1` and 3.24 s of 16.98 on `x13-e5`. (E, from M)

## 4. What it would take to gain

All E; nothing here was built.

| Change | Possible gain on x13-e5 |
|---|---|
| Phase one processes only the added specs in iterations 2 and 3 | about 1 s |
| Output reused per spec, or smaller units, so phase two makes about 200 specs, not 2,910 | up to about 1 s here, plus code generation time |
| Store the nodes between passes, so a spec entering late does not run the earlier passes again | part of the first row; costs a larger store |
| Make the shared start cheaper (`decide` 0.41 s, graph 0.27 s) | helps parts equally |

Without the first two, S2 stays level with parts.

## 5. Cost of looking up scattered facts

- Ordinary edits: 13 to 27 ms to read and decode the store, 18 to 37 ms per search for readers. Not a problem. (M)
- `x12-e4`: 0.78 to 0.80 s for each main search for readers, repeated per iteration. This is a problem. (M)
- The store is a 9.6 MB file. Writing it adds 4.7 s to the full build. (M)
- Updating the store after an edit was not timed on the compiler's source.

## 6. Where S2 does not apply (R, found while building)

These are not functions of one spec and the facts it reads:

| Step | What it needs |
|---|---|
| Call cycles for the inliner | the whole cycle: a new edge can turn other specs recursive |
| Liveness | reachability over the whole graph |
| `$sret` / `$psplit` / thunk solve, `$hashed` promotion | a solve over groups of specs |
| Representation choices, wrapper erasure | evidence from every use of a type |
| Hoisted constants and forwarders | shared by several users; exist while one of them does |
| "Which spec of this function matches", a member's arity | all specs of the function |
| Lambda ownership | all homes of the lambda; one is the representative |
| Unit contents, bucket counts | all specs in the unit |

Hard to run on a subset: the inliner (needs full bodies of what it copies, and cycle facts), member index and arities (need all specs of a function), settle (works on groups). Stamp, annotate and cse/hoist were straightforward.

## 7. Size of the code (M)

- `PerSpec.elm` 2,969 lines and `SpecStore.elm` 303 lines, both new.
- 211 lines added and 80 removed in seven existing files. Part of `Partial.elm`'s change is wa-merge's `laterNow` fix, carried over.
- S2 still uses parts' index, start and unit store, so it is an addition to that code, not a replacement.

## 8. Bugs S2 had that parts does not

| Bug | Found by | State |
|---|---|---|
| **Forwarders**: the reference walk missed two callback forms, so new kernel forwarders had no spec or unit | 10 of 112 small programs | fixed |
| **`$hashed` bodies**: the candidate was a stand-in without its body | `hashed-seed-new` | fixed |
| **Member arities**: phase two used arities from phase one's partial graph; an arity also depends on all specs of the function | `tied`, `nl-e5`, `x13-e5` | fixed |
| **Owner hand-over**: when the spec owning a shared lambda vanished, its new symbol did not reach the caller | random programs 1000 and 1188 | fixed |
| **Too much redone** (speed only): all readers of a function were redone when it gained or lost a spec | `x13-e5` 6,891 to 197 specs, `x12-e4` 11,502 to 1,715 | fixed |
| **`x12-e4` crash** | the edit itself | **open** |

Chains 202 and 212 also failed before the owner hand-over fix and pass after it; I did not trace them separately. The likely common cause (E) is that S2 must name every fact a spec reads, while parts hides a missed one by redoing a wide ring.

**The `x12-e4` crash.** `Context.signatureOf: MONO_011 no node for SpecId 21390`. The dump is from `s6`; `s7` fails the same way.

- Spec 21390 is `Utils_Bytes_Encode_stdDict_$_1693936179537128`. It is marked dead: in no stored live set and not wanted.
- Its user is `List_map_$_4171293665670696`, itself unchanged but in a unit that is rebuilt.
- In the stored build that user no longer refers to 21390 after inlining (`after` lists 33538, 3672, 3713, 21175, 21223, 1629, 41377).
- In phase two the same user is inlined again and still refers to it (`node` lists 3713, 3672, 21390, 41377).

So the second inlining decides differently from the stored one. Why is unexplained.

## 9. Correctness checks (M)

| Check | Binary | Result |
|---|---|---|
| Small programs, `pm` 260, with work really skipped | s7 | 112 of 112 same |
| Random programs 1000 and 1188 (failed before) | s7 | same |
| Chains 202 and 212 with write-back (failed before) | s7 | 6 of 6 builds same, each |
| The six edits in section 2 | s7 | 5 same, `x12-e4` crashes |
| Random programs | s5 | 198 of 200 (the 2 failures are fixed in s7) |
| Chains of several edits | s5 | 171 of 173 builds (the 2 failures are fixed in s7) |

## 10. Not verified

- The 27-edit sweep was not run. `none` and `nl-e3` were last checked on older binaries (s3/s4).
- No large random or chain batch on `s7`, as instructed.
- Write-back on the compiler's source: neither correctness nor time.
- One cache written back by both schemes in turn: assume it breaks.
- The rebased source.
- The cause of the `x12-e4` crash, and whether smaller edits can hit it.
