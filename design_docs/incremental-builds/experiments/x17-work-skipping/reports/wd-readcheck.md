# wd-readcheck: can a logged-read check find the reads the lists miss?

M = measured (one run each, P machine: container, Xeon 6521P, 24 CPUs, 15 GB, shared with other tracks), R = read in code, E = estimated.
**Trees.** "Old" = the source before the rebase of 2026-12-28 21:37 (copy of `t6-organize/src`). "New" = `/work/compiler/src` after it, with the same check mode merged in. All workload runs are on the old tree. Small and random programs were run on both. Line numbers are of the old tree unless marked "new".

## Asked
Can a mechanical check find reads that the hand-written lists miss, and what does logging every read cost?

## Done
- **Check mode** (`P/src`, `Compiler/MonoOpt/Ask.elm`, `patch.py`): the tables that the inliner, known constructors, ABI cloning, member arity and call annotation read are wrapped in opaque types (`Tab`, `DTab`). The type checker then finds the read sites. Each read is written out with `Debug.log` as (question, answer), *also when the answer is "absent"*. Nothing is threaded through the passes. A few reads (erasure, `cafOf`, constant hoisting) are wrapped by hand at the site. About 280 changed lines in 8 files, plus `Ask.elm`.
- **Oracle** (`oracle.py`): base and edit are both built in full, each with its log. For each spec with the same input node, "unchanged" is predicted if its answers are equal, in order. A changed result with equal answers is a MISSED read. If the first difference is a *question* and not an answer, something unlogged steered the pass (STEERED).
- **Covered:** representation (R), inliner with known constructors (I), global optimization (G), rows of the code generation tables (C), slice columns.
- **Not logged:** the ~75 lookups of code generation (only their results are compared), what builds the tables, liveness, `calledHomes`, sharing of hoisted constants, the raw member tables inside ABI cloning (their outcome is logged).

## 1. Reads found without a logged answer (M)
| Read | Site | Smallest program | Found as | In t9's READS.md |
|---|---|---|---|---|
| Symbol of the callback's lambda in a stamp. It counts the lambdas of the owner, inner ones included | stamp made at `AbiCloning.elm:2303, 2541-2634`; symbol read at `Slices.elm:1228`, `Expr.elm:1320` | `t4 inner-lambda`: `List.map (\w -> List.sum (List.map (\v -> v + w) [ 5, w ])) xs` gains or loses the inner lambda; `List.map` changes | MISSED, G, 3 small programs, and 4 of the first 60 random ones | E5 (the lookup), not this effect; it is t4's fault D |
| Was the callee split into a constant (`cafOf`) | `GlobalOptimize.elm:480-488` | `t9 caf-gained` | STEERED, G, 2 specs | D1 |
| Does a caller want a `$hashed` twin | `Expr.elm:4202, 4207`, `Functions.elm:505`, `Slices.elm:1054` | `t4 hashed-seed-new`, `hashed-seed-gone` (the only `Hash.hashed (G.g ..)` comes or goes) | MISSED, C | E10 (t4's fault H) |
| Number of buckets of the module | `Units.elm:260` (slice column c2) | `relations bucket-up`, `bucket-down`, 220 rows | slice column | E14 |
| Body copied by bytes fusion | `Expr.elm:3500`, `Slices.elm:525` (column c5) | `t9 fusion-body` | slice column | E4 |
| Is the spec still live | `Prune.elm` | `gone-revive`, `gone-unrevive`, `hollow` | spec in one build only | A1, A9 |

- **No read was found that t9's table does not list.** The first row is new only in what it does.
- The first two were unlogged at first and are logged now. With them logged, R, I and G have **0 missed**.
- **The first one is gone in the new tree** (M: none of the three programs moves, and leaving the symbol out of the answer causes no miss). Lambdas are now named by their place in the source (R: new `StableNames.elm`, module comment). So stamps need no separate rule for it.

### Result with these logged (M)
| Programs | Tree | Same specs, G | Missed R / I / G | Missed C |
|---|---|---|---|---|
| 113 small | old | 2,724 | 0 / 0 / 0 | 2 (`$hashed`) |
| 139 small | new | 3,303 | 0 / 0 / 0 | 2 (`$hashed`) |
| 1,683 random | old | 88,114 | 0 / 0 / 0 | 0 |
| 1,083 random | new | 58,396 | 0 / 0 / 0 | 0 |
| 9 edits of the workload | old | ~54,000 each | 0 / 0 / 0 | 0 |

The random edits change a body, an annotation, a type or a use.

## 2. The workload (M, old tree)
| Edit | Specs with changed input (R / I / G) | Answers moved, of about 300,000 | Specs changed by an answer | False alarms | Missed | Read a changed spec, same answers (R / I / G) |
|---|---|---|---|---|---|---|
| `nl-e1` | 6 / 6 / 6 | 0 | 0 | 0 | 0 | 0 / 2 / 2 |
| `nl-e2` | 5 / 5 / 5 | 1 | 1 | 0 | 0 | 0 / 2 / 2 |
| `nl-e3` | 1 / 1 / 1 | 0 | 0 | 0 | 0 | 0 / 2 / 2 |
| `nl-e4` | 6 / 6 / 6 | 0 | 0 | 0 | 0 | 0 / 2 / 2 |
| `nl-e5` | 4 / 4 / 4 | 0 | 0 | 0 | 0 | 2 / 4 / 5 |
| `nl-e6` | 4 / 4 / 4 | 1 | 1 | 0 | 0 | 0 / 2 / 2 |
| `x13-e8` | 1 / 1 / 1 | 0 | 0 | 0 | 0 | 65 / 110 / 115 |
| `x13-e5` | 184 / 184 / 184 | 0 | 0 | 0 | 0 | 9 / 75 / 104 |
| `x12-e4` | 1621 / 1621 / 1621 | 45 | 45 | 0 | 0 | 1 / 7 / 7 |

- "Read a changed spec" = specs that asked about a changed spec and got the same answers. They are what early cut-off saves.
- For `nl-e1` the first prototype worked on about 2,000 specs in the first round and needed a second. Asked this precisely, 6 specs change and *no* answer moves.
- `x12-e4` had 7 wrong specs in the prototype. Here 45 specs change through an answer and all 45 are predicted.
- Bundles of the check compiler have the md5 of the known full builds in `pm/log/all2.txt` for `nl-e1` to `nl-e6`, `x13-e5`, `x13-e8` (for `x12-e4`: the value in its "full" column). So the log does not change the output.
- **Not run:** 18 of the 27 edits: `x12-e1`, `x12-e10`, `x12-e2`, `x12-e3`, `x12-e5`, `x12-e6`, `x12-e7`, `x12-e8`, `x12-e9`, `x13-e1`, `x13-e10`, `x13-e11`, `x13-e2`, `x13-e3`, `x13-e4`, `x13-e6`, `x13-e7`, `x13-e9`. The lock was too busy.

## 3. False alarms: an answer moved, the result did not (M)
| Kind | Workload, 9 edits | 113 small, old | 139 small, new | 389 random, old | 393 random, new |
|---|---|---|---|---|---|
| `G.resolve`, the stamp for a call | 0 | 10 | 0 | 32 | 0 |
| `I.body`, body of a function that may be copied | 0 | 0 | 0 | 30 | 51 |
| `H.debugFree`, may the constant be hoisted | 0 | 2 | 2 | 0 | 0 |
| `G.origin`, the `fixed` flag | 0 | 0 | 0 | 1 | 1 |

- `I.body`: the answer is the whole body, and the inliner looks at it and then does not copy it. A finer answer ("too large", "recursive") would remove most of these (E).
- The other kinds gave none.

## 4. Has each kind of question teeth? (M)
Each kind was left out of the comparison in turn. A kind that is needed must then give misses.
- **Needed, shown:** types after erasure, `I.body`, `G.resolve`, `G.caf`, `G.origin` with its `fixed` flag (`t9 prefix-fixed`), `G.papmatch` (`x12-e4`, random programs).
- **Never decided alone in any run:** `R.ctorSpec`, `I.loop`, `I.arity`, `K.ctor`, `G.callee`, `G.signature`, `G.index`, `G.members`, `G.match`, `H.ctor`, `H.bytesSpecs`, `H.debugFree`. Ten programs written for this (`mycases.py`) did not change that. These reads are logged, but the tests would *not* notice if one were forgotten. For the tables, the opaque type is the protection.

## 5. Size of the log (M, base build)
| Kind | Asked | Distinct per spec | Distinct questions |
|---|---|---|---|
| `I.body` | 244,118 | 105,664 | 46,801 |
| `I.loop` | 245,842 | 107,381 | 48,484 |
| `I.arity` | 32,422 | 12,003 | 6,364 |
| `K.ctor` | 30,463 | 14,639 | 6,908 |
| `R.ctorSpec` | 28,272 | 18,741 | 7,588 |
| `G.callee` | 318,326 | 82,269 | 39,102 |
| `G.name` | 94,484 | 65,326 | 33,444 |
| `G.index`, `resolve`, `members`, `origin` | 130,749 | 56,598 | 32,237 |
| `G.papmatch`, `match`, `signature`, `caf` | 3,195 | 1,819 | 1,157 |
| `H.*` | 278,150 | 173,176 | 79,073 |
| **all** | **1,406,021** | **637,616** | **301,158** |

- As text: 64 MB, 2.18 million lines.
- Stored per module, with part-local numbers and a 6-byte hash per answer: 10.8 MB, 5.7 MB compressed (size computed in Python, no codec written). `elm/core:List` alone is 0.94 MB, the median module 4 KB. The prototype's whole fact store was 6.6 MB.
- One 8-byte hash over all answers per spec and pass would be 1.2 MB, but the questions are still needed to compute it again.

## 6. Time (M, one run each, cold caches, phases that always run over everything)
| Phase | No log | Asks rendered and hashed, nothing written | Written with `Debug.log` |
|---|---|---|---|
| representation | 2.1 s | 2.4 s | 2.9 s |
| inline | 1.0 s | 1.3 s | 8.1 s |
| global optimization | 2.6 s | 4.7 s | 20.5 s |
| **sum** | **5.7 s** | **8.4 s** | **31.5 s** |

- **Check mode: about +26 s**, nearly all of it for writing. **Asks alone: about +2.7 s**, with strings built for every ask and nothing kept once.
- The middle column is a cost probe, not a store: it leaves out collecting and writing.
- Total times are not compared: the runs did not compile the same number of modules. Memory of the log alone was not separated. With the dumps the check build peaked at 3.3 GB warm and 6.2 GB cold (one earlier warm run: 8.3 GB).

## 7. Is the scheme sound with this log?
**In R, I and G: no counterexample left in these runs.** It is not a proof (section 4). Three groups of questions cannot be answered from the thing they name:
- **All specs of a global** (`G.papmatch`, `G.match`): a second spec of the same function changes the answer.
- **The member** (`G.index`, `resolve`, `members`, `origin`): the asking node does not name the holders. Members have few of them: median 1, 99 % at most 4, at most 95 (M). The `fixed` flag comes from the declared type, so it moves with no holder changed (M: every case of an answer that moved while the holders did not was this flag or `papmatch`).
- **Position:** liveness, call cycles, buckets, `$hashed`.

*How to store them without a walk over the program (E):* an index from global to its specs and from member to its holders, each entry with the hash of the answer's inputs. Update only the entries of changed parts, then ask again the questions filed under a changed entry. The median question has 1 reader and 99 % have at most 48, so this list is short. `Basics.append` has 1,375 readers, so compare its answer before going to the readers. Position questions stay on the integer graph (step 5 of the plan).

About 9 % of the inliner's questions are about specs that the asking node does not name (reached through copied bodies). So the asks must come from the reading function, not from the node's references.

## 8. Verdict
- **Fit to stay as a gate: yes, as a separate mode, not in every build.** What it takes:
  1. The opaque tables in the real source, so that a new read without a question does not compile. This is the lasting part.
  2. The hand-wrapped reads (`cafOf`, erasure, hoisting, signatures) moved behind the same tables.
  3. The writer behind a setting. `Debug.log` cannot stay: the compiler is built without `--debug`.
  4. The comparison in a script, over the small programs (about 30 s for the 113) and a few hundred random ones. The workload is for occasional runs: about 110 s an edit with the dumps.
  5. A plant test for every kind. Twelve kinds have none today.
- **Same wrappers for the stored asks: plausible, not shown.** Rendering costs up to 2.7 s, and only the changed parts would pay it in a warm build (E). In Elm the asks must be returned as values. That threading was not built, so its cost is unknown.

## 9. Proposed changes to the plan
1. **Stage 2, smallest version:** opaque tables for the inliner and ABI cloning, the check mode, the oracle over small and random programs. Before any store is written.
2. **Asks:** store (question, hash of the *answer*) as given by the reading function, "absent" included. Not hashes of the thing asked about.
3. **Do not ask again from offers alone.** `papmatch`, `match` and the member questions need the two indexes of section 7. Add the `fixed` flag to a member's answer.
4. **Rule 4:** after the rebase a stamp needs no rule for the numbers of inner lambdas. Compare owner, layouts and symbol.
5. **`$hashed`, buckets, liveness, fused bodies** stay separate rules. The ask log does not cover them.
6. **Tests:** one plant per kind. State which kinds have none.
7. **Expected work:** after `nl-e1` to `nl-e6` a precise comparison redoes 1 to 7 specs (M). A second round there is a sign of too coarse an answer.

## Not verified
- The missing edits above; any edit of the workload on the new tree; development mode; chains of edits.
- Reads inside code generation: only their results were compared.
- A read that nobody wrapped and that no test program exercises stays invisible.
- About 22 % of the random programs of `gen2.py` did not compile (the generator shadows names) and were left out.

## Files
All in `/tmp/claude-1000/s/122492253417/scratchpad/inv/wd-readcheck/`: `P/src` (old tree with check mode), `rebased-src` (new tree with check mode), `patch.py`, `patch2.py`, `oracle.py`, `sources.py`, `reach.py`, `costs.py`, `small.py`, `ab_small.py`, `ofuzz.py`, `gen2.py`, `mycases.py`, `edits.py`, `edits.json`, `R/` (results on the new tree), `P/log`, `P2/log`.
